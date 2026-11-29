// "Chromecast preview": the picture that visualiser casting will send, drawn live in
// a foobar2000 window - View > Visualizations > Chromecast preview, or as a panel in
// a layout. It exists so that the layout can be designed and judged on the PC,
// without a device, whatever the output device is.
//
// What it draws today: the layout (cover, the text lines, elapsed and total time, a
// progress bar) from what foobar2000 is playing, with a simple spectrum standing in
// for the visualiser. The text lines come from title-formatting scripts.
//
// It is built to cost as little as it can:
//  - Normally the layout is drawn straight into the window, scaled to fit: no picture
//    is kept anywhere. Only when a resolution is being simulated (right-click: 1080p,
//    720p, 480p) is it drawn into a target of that size first.
//  - A picture is drawn only when something in it changed: every tick while music is
//    playing (the spectrum moves), otherwise only when the text, time or cover does.
//  - While the window cannot be seen, nothing is drawn and the graphics objects are
//    given back; they are made again when it is next shown.
//  - The cover is read, decoded and scaled down on a background thread; only the
//    small result is kept, on the graphics card.
//  - The text is laid out once per change, not once per picture.
//
// Other components' elements can stand in the picture, as child windows: the
// visualiser chosen from the right-click menu, and the waveform minibar as the
// progress bar when it is installed. Each is an ordinary second instance of the
// element, as if it had been added to a layout; its own right-click menu sets it up,
// and those settings are kept for the cast to use. Without them (or if one fails to
// start) the built-in spectrum and a plain bar are drawn.
#include <SDK/foobar2000.h>

#include <SDK/configStore.h>

#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/attributes.h"
#include "layout_colours.h"
#include "video_settings.h"
#include "vis_host.h"

namespace foc {
namespace {

using Microsoft::WRL::ComPtr;

constexpr GUID kPreviewGuid = {0x3b1d9c64, 0x7a25, 0x4e8f, {0xa3, 0x16, 0x5c, 0x90, 0x2e, 0x47, 0xd1, 0x8b}};
// IDWriteFactory's identifier. Its header offers it only through a compiler extension.
constexpr GUID kTextFactoryId = {
    0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};
constexpr const wchar_t* kWindowClass = L"foo_out_chromecast.preview";
constexpr UINT_PTR kFrameTimer = 1;
constexpr UINT kFrameMs = 33;        // about 30 pictures a second: a preview, not the stream
constexpr int kTextEveryTicks = 15;  // the text lines are re-read twice a second

// The layout is designed on a 1920x1080 canvas and scaled to the size drawn.
constexpr float kCanvasWidth = 1920.0F;
constexpr float kCanvasHeight = 1080.0F;
// "Draw straight into the window", as opposed to a simulated resolution.
constexpr int kFitWindow = 0;

// The text lines, as title-formatting scripts. Square brackets hide a part whose
// fields are missing. (To become settings; these are the defaults.)
constexpr std::array<const char*, 6> kScripts{
    "[%title%]",
    "[%artist%]",
    "[%album%][ '('%date%')']",
    "[%album artist%][  '|'  track %tracknumber%[ of %totaltracks%]][  '|'  disc %discnumber%[ of "
    "%totaldiscs%]]",
    "[$if2(%label%,%publisher%)][  '|'  $if2(%catalognumber%,%catalog%)]",
    "[%codec%][  '|'  %__bitspersample% bit][  '|'  %samplerate% Hz][  '|'  %bitrate% kbps][  '|'  "
    "%channels%]"};
// Which script is which line. Each is also the number of the place its text is kept.
constexpr std::size_t kTitleLine = 0;
constexpr std::size_t kArtistLine = 1;
constexpr std::size_t kAlbumLine = 2;
constexpr std::size_t kDetailLine = 3;
constexpr std::size_t kLabelLine = 4;
constexpr std::size_t kFormatLine = 5;
// Further places for text that does not come from a script.
constexpr std::size_t kNothingPlace = 6;
constexpr std::size_t kElapsedPlace = 7;
constexpr std::size_t kTotalPlace = 8;
constexpr std::size_t kProblemPlace = 9;
constexpr std::size_t kPlaces = 10;

std::wstring wide(std::string_view text) {
  if (text.empty()) {
    return {};
  }
  const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(static_cast<std::size_t>(std::max(length, 0)), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length);
  return out;
}

std::wstring clock_text(int seconds) {
  constexpr int kSecondsPerMinute = 60;
  return std::format(L"{}:{:02}", seconds / kSecondsPerMinute, seconds % kSecondsPerMinute);
}

// What is playing, as the layout needs it.
struct NowPlaying {
  std::array<std::wstring, kScripts.size()> lines;
  std::wstring elapsed;
  std::wstring total;
  double position = 0.0;
  double length = 0.0;
  int second = -1;        // the whole second `elapsed` was written for
  int total_second = -1;  // and `total`
  bool playing = false;
  bool paused = false;
};

// A cover, decoded and scaled down: 32-bit pixels, blue first, ready for the
// graphics card.
struct CoverPixels {
  std::vector<BYTE> pixels;
  UINT width = 0;
  UINT height = 0;
  std::uint64_t generation = 0;
};

// Shared with the background task that reads covers, so that a result arriving after
// the window has gone, or after the track changed again, is simply dropped.
struct Shared {
  HWND window = nullptr;
  std::uint64_t generation = 0;
  CoverPixels cover;  // waiting to be handed to the graphics card; empty afterwards
  bool cover_changed = false;
};

// Decodes a picture file and scales it so that its longer side is at most 512
// pixels: a 3000x3000 cover would otherwise take 36 MB. Runs on a background thread.
// The file's bytes are read in place, not copied.
void decode_cover(const album_art_data_ptr& file, CoverPixels& out) {
  constexpr UINT kLongestSide = 512;
  constexpr UINT kBytesPerPixel = 4;
  // This thread may or may not have COM set up; set it up for the time being.
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  {
    ComPtr<IWICImagingFactory> imaging;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> source;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    void* created = nullptr;
    // The decoder takes the bytes as writable but only reads them.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    auto* bytes = const_cast<BYTE*>(static_cast<const BYTE*>(file->data()));
    UINT width = 0;
    UINT height = 0;
    if (CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                         &created) >= 0 &&
        created != nullptr) {
      imaging.Attach(static_cast<IWICImagingFactory*>(created));
    }
    if (imaging != nullptr && imaging->CreateStream(&stream) >= 0 &&
        stream->InitializeFromMemory(bytes, static_cast<DWORD>(file->size())) >= 0 &&
        imaging->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder) >=
            0 &&
        decoder->GetFrame(0, &source) >= 0 && source->GetSize(&width, &height) >= 0 && width > 0 &&
        height > 0) {
      const UINT longest = std::max(width, height);
      const UINT scaled_width =
          longest > kLongestSide ? std::max(1U, (width * kLongestSide) / longest) : width;
      const UINT scaled_height =
          longest > kLongestSide ? std::max(1U, (height * kLongestSide) / longest) : height;
      std::vector<BYTE> pixels(static_cast<std::size_t>(scaled_width) * scaled_height * kBytesPerPixel);
      if (imaging->CreateBitmapScaler(&scaler) >= 0 &&
          scaler->Initialize(source.Get(), scaled_width, scaled_height, WICBitmapInterpolationModeFant) >=
              0 &&
          imaging->CreateFormatConverter(&converter) >= 0 &&
          converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
                                0.0, WICBitmapPaletteTypeMedianCut) >= 0 &&
          converter->CopyPixels(nullptr, scaled_width * kBytesPerPixel, static_cast<UINT>(pixels.size()),
                                pixels.data()) >= 0) {
        out.pixels = std::move(pixels);
        out.width = scaled_width;
        out.height = scaled_height;
      }
    }
  }
  if (com >= 0) {
    CoUninitialize();
  }
}

// Where the layout leaves room for other components' elements, on the canvas.
constexpr D2D1_RECT_F kVisualiserArea{.left = 60.0F, .top = 60.0F, .right = 1860.0F, .bottom = 700.0F};
constexpr D2D1_RECT_F kBarArea{.left = 340.0F, .top = 1026.0F, .right = 1860.0F, .bottom = 1068.0F};

using video_settings::kAsCastKey;
using video_settings::kVisualiserKey;

std::string settings_key(const GUID& element) {
  return video_settings::element_settings_key(element);
}

struct ElementChoice {
  GUID id{};
  std::wstring name;
};

// Every visualisation element installed, except this one: the preview of the cast is
// not something to cast.
std::vector<ElementChoice> list_visualisers() {
  std::vector<ElementChoice> found;
  service_enum_t<ui_element> all;
  service_ptr_t<ui_element> element;
  while (all.next(element)) {
    if (element->get_subclass() != ui_element_subclass_playback_visualisation ||
        element->get_guid() == kPreviewGuid) {
      continue;
    }
    pfc::string8 name;
    element->get_name(name);
    found.push_back(ElementChoice{.id = element->get_guid(),
                                  .name = wide(std::string_view(name.c_str(), name.length()))});
  }
  std::ranges::sort(found, {}, &ElementChoice::name);
  return found;
}

// The element whose name contains `part` (lower case), whatever its kind. Null if none.
GUID find_element_named(std::string_view part) {
  service_enum_t<ui_element> all;
  service_ptr_t<ui_element> element;
  while (all.next(element)) {
    pfc::string8 name;
    element->get_name(name);
    std::string lower(name.c_str(), name.length());
    std::ranges::transform(lower, lower.begin(), [](char character) {
      return (character >= 'A' && character <= 'Z') ? static_cast<char>(character - 'A' + 'a') : character;
    });
    if (lower.find(part) != std::string::npos) {
      return element->get_guid();
    }
  }
  return pfc::guid_null;
}

// Another component's element shown inside ours, as a child window.
class Hosted {
 public:
  Hosted() = default;
  ~Hosted() {
    close();
    if (callback_.is_valid()) {
      callback_->orphan();  // an element still holding it now talks to nobody
    }
  }
  Hosted(const Hosted&) = delete;
  Hosted& operator=(const Hosted&) = delete;
  Hosted(Hosted&&) = delete;
  Hosted& operator=(Hosted&&) = delete;

  [[nodiscard]] bool open() const noexcept { return instance_.is_valid(); }

  // Makes an instance of the element as a child of `parent`, with the settings it
  // was last left with. False if it cannot be made.
  bool start(HWND parent, const GUID& which) {
    close();
    try {
      service_ptr_t<ui_element> element;
      if (!ui_element::g_find(element, which)) {
        return false;
      }
      ui_element_config::ptr settings = element->get_default_configuration();
      const fb2k::memBlockRef stored = fb2k::configStore::get()->getConfigBlob(settings_key(which).c_str());
      if (stored.is_valid() && stored->size() > 0) {
        settings = ui_element_config::g_create(which, stored->data(), stored->size());
      }
      instance_ = element->instantiate(parent, settings, callback());
      id_ = which;
    } catch (const std::exception&) {
      instance_.release();
    }
    return instance_.is_valid();
  }

  // Remembers the element's settings and takes it down.
  void close() {
    if (instance_.is_empty()) {
      return;
    }
    try {
      const ui_element_config::ptr settings = instance_->get_configuration();
      if (settings.is_valid()) {
        fb2k::configStore::get()->setConfigBlob(settings_key(id_).c_str(), settings->get_data(),
                                                settings->get_data_size());
      }
    } catch (const std::exception&) {
      id_ = pfc::guid_null;  // its settings could not be read: the earlier ones stay
    }
    HWND window = instance_->get_wnd();
    if (window != nullptr && IsWindow(window) != 0) {
      DestroyWindow(window);
    }
    instance_.release();
    placed_ = RECT{};
  }

  // Moves it to `area` of the parent window, if it is not there already.
  void place(const RECT& area) {
    if (instance_.is_empty() || EqualRect(&area, &placed_) != 0) {
      return;
    }
    placed_ = area;
    SetWindowPos(instance_->get_wnd(), nullptr, area.left, area.top, area.right - area.left,
                 area.bottom - area.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  }

 private:
  using Receiver = LayoutColours;

  using Callback = ui_element_instance_callback_impl<ui_element_instance_callback_receiver>;
  // The object the element holds on to; it passes questions on to `receiver_`.
  ui_element_instance_callback_ptr callback() {
    if (callback_.is_empty()) {
      callback_ = fb2k::service_new<Callback>(&receiver_);
    }
    return callback_;
  }

  Receiver receiver_;
  service_ptr_t<Callback> callback_;
  ui_element_instance_ptr instance_;
  GUID id_{};
  RECT placed_{};
};

class Preview {
 public:
  explicit Preview(HWND window) : shared_(std::make_shared<Shared>()) {
    shared_->window = window;
    for (std::size_t index = 0; index < kScripts.size(); ++index) {
      titleformat_compiler::get()->compile_safe(scripts_.at(index), kScripts.at(index));
    }
    chosen_ = fb2k::configStore::get()->getConfigGUID(kVisualiserKey);
    as_cast_ = fb2k::configStore::get()->getConfigBool(kAsCastKey, false);
    try {
      visualisation_manager::get()->create_stream(spectrum_, visualisation_manager::KStreamFlagNewFFT);
    } catch (const std::exception&) {
      spectrum_.release();
    }
  }
  ~Preview() { shared_->window = nullptr; }
  Preview(const Preview&) = delete;
  Preview& operator=(const Preview&) = delete;
  Preview(Preview&&) = delete;
  Preview& operator=(Preview&&) = delete;

  [[nodiscard]] int height() const noexcept { return height_; }
  void set_height(int height) noexcept {
    height_ = height;
    picture_.Reset();
    frame_.Reset();  // drawn at another size from now on
  }

  [[nodiscard]] GUID chosen() const noexcept { return chosen_; }
  // Chooses the visualiser shown; null is the built-in spectrum.
  void choose(const GUID& visualiser) {
    chosen_ = visualiser;
    fb2k::configStore::get()->setConfigGUID(kVisualiserKey, visualiser);
    restart_hosted();
  }

  [[nodiscard]] bool as_cast() const noexcept { return as_cast_; }
  // Chooses how the visualiser is drawn: as an ordinary second instance in a child
  // window, or - as the cast will - by a private copy whose pictures are composed in.
  void set_as_cast(bool as_cast) {
    as_cast_ = as_cast;
    fb2k::configStore::get()->setConfigBool(kAsCastKey, as_cast);
    restart_hosted();
  }

  // One tick of the timer: re-read what is playing; ask for a picture if one is due.
  void tick(HWND window) {
    refresh_layout_accent();  // the theme may have changed
    if (IsWindowVisible(window) == 0 || IsIconic(GetAncestor(window, GA_ROOT)) != 0) {
      // Nobody can see it: no work, and nothing held on the graphics card.
      if (target_ != nullptr) {
        discard_graphics();
        factory_.Reset();
        restart_hosted();
      }
      return;
    }
    host_elements(window);
    const bool changed = refresh();
    const bool new_picture = feed_copy();
    // Our own spectrum and bar move with the music; hosted elements draw themselves.
    const bool ours_move = !(visualiser_.open() || offline_picture_ != nullptr) || !bar_.open();
    const bool moving = now_.playing && !now_.paused && ours_move;
    if (moving || changed || new_picture || shared_->cover_changed || target_ == nullptr) {
      InvalidateRect(window, nullptr, FALSE);
    }
  }

  void paint(HWND window) {
    PAINTSTRUCT state{};
    BeginPaint(window, &state);
    if (prepare(window)) {
      RECT client{};
      GetClientRect(window, &client);
      // Fitted to the window, keeping 16:9; black bars take up any difference.
      const auto width = static_cast<float>(client.right);
      const auto height = static_cast<float>(client.bottom);
      const float scale = std::min(width / kCanvasWidth, height / kCanvasHeight);
      const float left = (width - (kCanvasWidth * scale)) / 2;
      const float top = (height - (kCanvasHeight * scale)) / 2;
      const auto in_window = [scale, left, top](const D2D1_RECT_F& area) {
        return RECT{.left = std::lround(left + (area.left * scale)),
                    .top = std::lround(top + (area.top * scale)),
                    .right = std::lround(left + (area.right * scale)),
                    .bottom = std::lround(top + (area.bottom * scale))};
      };
      visualiser_.place(in_window(kVisualiserArea));
      bar_.place(in_window(kBarArea));
      if (frame_ != nullptr) {
        // A simulated resolution: the picture is drawn at that size first.
        frame_->BeginDraw();
        canvas_ = frame_.Get();
        draw_frame();
        (void)frame_->EndDraw();
      }
      target_->BeginDraw();
      target_->Clear(D2D1::ColorF(0x000000));
      if (frame_ != nullptr) {
        target_->DrawBitmap(
            picture_.Get(),
            D2D1::RectF(left, top, left + (kCanvasWidth * scale), top + (kCanvasHeight * scale)), 1.0F,
            D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
      } else {
        // Straight into the window: the canvas's units are scaled to fit.
        target_->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) *
                              D2D1::Matrix3x2F::Translation(left, top));
        canvas_ = target_.Get();
        draw_frame();
        target_->SetTransform(D2D1::Matrix3x2F::Identity());
      }
      canvas_ = nullptr;
      if (target_->EndDraw() == D2DERR_RECREATE_TARGET) {
        discard_graphics();  // the graphics device went away: rebuilt at the next paint
      }
    }
    EndPaint(window, &state);
  }

  void resize(UINT width, UINT height) {
    if (target_ != nullptr) {
      (void)target_->Resize(D2D1::SizeU(width, height));
    }
  }

 private:
  // Starts the elements that stand in the picture: once each time the window comes
  // into view. One that cannot be started leaves its place to our own drawing.
  void host_elements(HWND window) {
    if (hosted_tried_) {
      return;
    }
    hosted_tried_ = true;
    if (chosen_ != pfc::guid_null && as_cast_) {
      constexpr float kHalf = 0.5F;
      offline_.start(chosen_, static_cast<int>((kVisualiserArea.right - kVisualiserArea.left) + kHalf),
                     static_cast<int>((kVisualiserArea.bottom - kVisualiserArea.top) + kHalf));
      offline_.set_track(track_);
    } else if (chosen_ != pfc::guid_null && !visualiser_.start(window, chosen_)) {
      problem_ = L"The chosen visualizer could not be started: showing the built-in spectrum.";
    }
    const GUID minibar = find_element_named("minibar");
    if (minibar != pfc::guid_null) {
      (void)bar_.start(window, minibar);
    }
    InvalidateRect(window, nullptr, FALSE);
  }

  // Takes the hosted elements down; they are started again at the next tick.
  void restart_hosted() {
    visualiser_.close();
    bar_.close();
    offline_.stop();
    offline_frame_ = HostedFrame{};
    offline_picture_.Reset();
    fed_until_ = -1.0;
    hosted_tried_ = false;
    problem_.clear();
  }

  // Gives the private copy the sound that has been played since last time, and takes
  // its latest picture. True if there is a new picture to show.
  bool feed_copy() {
    constexpr double kLongestGap = 0.5;  // more than this unfed: start afresh
    constexpr double kFirstStretch = 0.1;
    if (offline_.state() == VisualiserHost::State::Idle) {
      return false;
    }
    if (offline_.state() == VisualiserHost::State::Failed) {
      const std::string why = offline_.problem();
      const bool told = !problem_.empty();
      problem_ = wide(why) + L" Showing the built-in spectrum.";
      offline_picture_.Reset();
      return !told;
    }
    double now = 0.0;
    if (spectrum_.is_valid() && spectrum_->get_absolute_time(now)) {
      if (fed_until_ < 0.0 || now < fed_until_ || now - fed_until_ > kLongestGap) {
        fed_until_ = now - kFirstStretch;
      }
      if (now > fed_until_ && spectrum_->get_chunk_absolute(feed_chunk_, fed_until_, now - fed_until_) &&
          feed_chunk_.get_sample_count() > 0) {
        const std::size_t frames = feed_chunk_.get_sample_count();
        const std::size_t channels = feed_chunk_.get_channel_count();
        const audio_sample* samples = feed_chunk_.get_data();
        feed_.resize(frames * channels);
        for (std::size_t index = 0; index < feed_.size(); ++index) {
          // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): frames x channels samples
          feed_.at(index) = static_cast<float>(samples[index]);
        }
        offline_.feed(feed_, feed_chunk_.get_srate(), static_cast<std::uint32_t>(channels), fed_until_);
        offline_.set_position(now_.position);
        fed_until_ += static_cast<double>(frames) / feed_chunk_.get_srate();
      }
    }
    return offline_.latest(offline_frame_.number, offline_frame_);
  }

  // The private copy's latest picture, on the graphics card.
  void take_copy_picture() {
    constexpr std::uint32_t kBytesPerPixel = 4;
    if (offline_frame_.number == 0 || offline_frame_.number == offline_shown_) {
      return;
    }
    const D2D1_SIZE_U size =
        D2D1::SizeU(static_cast<UINT32>(offline_frame_.width), static_cast<UINT32>(offline_frame_.height));
    if (offline_picture_ != nullptr) {
      const D2D1_SIZE_U held = offline_picture_->GetPixelSize();
      if (held.width != size.width || held.height != size.height) {
        offline_picture_.Reset();
      }
    }
    if (offline_picture_ == nullptr &&
        target_->CreateBitmap(
            size,
            D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)),
            &offline_picture_) < 0) {
      return;
    }
    (void)offline_picture_->CopyFromMemory(nullptr, offline_frame_.pixels.data(),
                                           size.width * kBytesPerPixel);
    offline_shown_ = offline_frame_.number;
  }

  // ---- what is playing

  // Re-reads what is playing. True if anything the picture shows has changed.
  bool refresh() {
    const playback_control::ptr playback = playback_control::get();
    bool changed = false;
    const bool playing = playback->is_playing();
    const bool paused = playing && playback->is_paused();
    changed = playing != now_.playing || paused != now_.paused;
    now_.playing = playing;
    now_.paused = paused;
    now_.position = playing ? playback->playback_get_position() : 0.0;
    now_.length = playing ? playback->playback_get_length() : 0.0;
    const int second = playing ? static_cast<int>(now_.position) : -1;
    if (second != now_.second) {
      now_.second = second;
      now_.elapsed = second >= 0 ? clock_text(second) : std::wstring();
      changed = true;
    }
    const int total_second = playing ? static_cast<int>(now_.length) : -1;
    if (total_second != now_.total_second) {
      now_.total_second = total_second;
      now_.total = total_second > 0 ? clock_text(total_second) : std::wstring(playing ? L"live" : L"");
      changed = true;
    }
    metadb_handle_ptr track;
    if (!playback->get_now_playing(track)) {
      track.release();
    }
    const bool new_track = track != track_;
    if (new_track) {
      track_ = track;
      offline_.set_track(track_);
      request_cover();
      changed = true;
    }
    if (new_track || ++ticks_since_text_ >= kTextEveryTicks) {
      ticks_since_text_ = 0;
      changed = refresh_lines(playback, playing) || changed;
    }
    return changed;
  }

  // Runs the scripts again. True if any line came out different.
  bool refresh_lines(const playback_control::ptr& playback, bool playing) {
    bool changed = false;
    for (std::size_t index = 0; index < kScripts.size(); ++index) {
      pfc::string8 text;
      if (playing && scripts_.at(index).is_valid()) {
        playback->playback_format_title(nullptr, text, scripts_.at(index), nullptr,
                                        playback_control::display_level_all);
      }
      std::wstring line = wide(std::string_view(text.c_str(), text.length()));
      if (line != now_.lines.at(index)) {
        now_.lines.at(index) = std::move(line);
        changed = true;
      }
    }
    return changed;
  }

  // Reads and decodes the track's front cover on a background thread: a cover on a
  // slow drive, or a very large one, must not hold up the window.
  void request_cover() {
    const std::uint64_t generation = ++shared_->generation;
    shared_->cover = CoverPixels{};
    shared_->cover_changed = true;  // the old cover goes at the next picture
    cover_lost_ = false;
    if (track_.is_empty()) {
      return;
    }
    fb2k::splitTask([shared = shared_, track = track_, generation] {
      const auto found = std::make_shared<CoverPixels>();
      found->generation = generation;
      try {
        const album_art_extractor_instance_v2::ptr extractor = album_art_manager_v2::get()->open(
            pfc::list_single(track), pfc::list_single(album_art_ids::cover_front), fb2k::noAbort);
        const album_art_data_ptr image = extractor->query(album_art_ids::cover_front, fb2k::noAbort);
        if (image.is_valid() && image->size() > 0) {
          decode_cover(image, *found);
        }
      } catch (const std::exception&) {
        found->pixels.clear();  // no cover, or it cannot be read: the layout shows none
      }
      fb2k::inMainThread([shared, found] {
        if (shared->window == nullptr || shared->generation != found->generation) {
          return;  // the window has gone, or another track has started since
        }
        shared->cover = std::move(*found);
        shared->cover_changed = true;
      });
    });
  }

  // ---- graphics

  // Makes sure everything needed to draw exists. False if it cannot be made.
  bool prepare(HWND window) {
    if (factory_ == nullptr &&
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()) < 0) {
      return false;
    }
    if (target_ == nullptr) {
      RECT client{};
      GetClientRect(window, &client);
      if (factory_->CreateHwndRenderTarget(
              D2D1::RenderTargetProperties(),
              D2D1::HwndRenderTargetProperties(
                  window, D2D1::SizeU(static_cast<UINT32>(client.right), static_cast<UINT32>(client.bottom))),
              &target_) < 0) {
        return false;
      }
      // One unit is one pixel: the window's size is given in pixels, and the picture
      // has its own fixed size whatever the display's scaling.
      constexpr float kUnscaled = 96.0F;
      target_->SetDpi(kUnscaled, kUnscaled);
      if (target_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush_) < 0) {
        target_.Reset();
        return false;
      }
      if (cover_lost_) {
        request_cover();  // it went with the graphics objects: fetch it again
      }
    }
    if (height_ != kFitWindow && frame_ == nullptr) {
      // The picture's own target, at the size being simulated.
      const auto height = static_cast<UINT32>(height_);
      const auto width = static_cast<UINT32>((static_cast<float>(height_) * kCanvasWidth) / kCanvasHeight);
      const D2D1_SIZE_F canvas = D2D1::SizeF(kCanvasWidth, kCanvasHeight);
      const D2D1_SIZE_U pixels = D2D1::SizeU(width, height);
      if (target_->CreateCompatibleRenderTarget(&canvas, &pixels, nullptr,
                                                D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE, &frame_) < 0 ||
          frame_->GetBitmap(&picture_) < 0) {
        frame_.Reset();
        return false;
      }
    }
    return prepare_text();
  }

  bool prepare_text() {
    if (text_factory_ != nullptr) {
      return true;
    }
    ComPtr<IUnknown> made;
    if (DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, kTextFactoryId, &made) < 0 ||
        made.As(&text_factory_) < 0) {
      return false;
    }
    constexpr std::array<float, 4> kSizes{48.0F, 35.0F, 29.0F, 25.0F};
    constexpr std::array<DWRITE_FONT_WEIGHT, 4> kWeights{DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                                         DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_WEIGHT_NORMAL,
                                                         DWRITE_FONT_WEIGHT_NORMAL};
    for (std::size_t index = 0; index < formats_.size(); ++index) {
      if (text_factory_->CreateTextFormat(L"Segoe UI", nullptr, kWeights.at(index), DWRITE_FONT_STYLE_NORMAL,
                                          DWRITE_FONT_STRETCH_NORMAL, kSizes.at(index), L"",
                                          &formats_.at(index)) < 0) {
        text_factory_.Reset();
        return false;
      }
      // One line each; a line too long for its place ends in an ellipsis.
      formats_.at(index)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
      ComPtr<IDWriteInlineObject> ellipsis;
      if (text_factory_->CreateEllipsisTrimmingSign(formats_.at(index).Get(), &ellipsis) >= 0) {
        const DWRITE_TRIMMING trimming{
            .granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER, .delimiter = 0, .delimiterCount = 0};
        formats_.at(index)->SetTrimming(&trimming, ellipsis.Get());
      }
    }
    return true;
  }

  // Gives back everything held on the graphics card.
  void discard_graphics() {
    cover_lost_ = cover_lost_ || cover_ != nullptr;
    cover_.Reset();
    brush_.Reset();
    picture_.Reset();
    frame_.Reset();
    offline_picture_.Reset();
    offline_shown_ = 0;
    target_.Reset();
  }

  // Hands a newly decoded cover to the graphics card and lets go of the pixels.
  void take_cover() {
    constexpr UINT kBytesPerPixel = 4;
    shared_->cover_changed = false;
    cover_.Reset();
    CoverPixels& cover = shared_->cover;
    if (!cover.pixels.empty()) {
      (void)target_->CreateBitmap(D2D1::SizeU(cover.width, cover.height), cover.pixels.data(),
                                  cover.width * kBytesPerPixel,
                                  D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                                                           D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                  &cover_);
    }
    cover = CoverPixels{};
  }

  void fill(D2D1_RECT_F area, std::uint32_t colour) {
    brush_->SetColor(D2D1::ColorF(colour));
    canvas_->FillRectangle(area, brush_.Get());
  }

  // Draws one line of text in its place. The laid-out text is kept until the text
  // changes, so that drawing it again costs no new layout.
  void label(std::size_t place, std::size_t format, const std::wstring& what, D2D1_RECT_F area,
             std::uint32_t colour, DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_LEADING) {
    if (what.empty()) {
      return;
    }
    Label& kept = labels_.at(place);
    if (kept.layout == nullptr || kept.text != what) {
      kept.layout.Reset();
      if (text_factory_->CreateTextLayout(what.c_str(), static_cast<UINT32>(what.size()),
                                          formats_.at(format).Get(), area.right - area.left,
                                          area.bottom - area.top, &kept.layout) < 0) {
        return;
      }
      kept.layout->SetTextAlignment(alignment);
      kept.text = what;
    }
    brush_->SetColor(D2D1::ColorF(colour));
    canvas_->DrawTextLayout(D2D1::Point2F(area.left, area.top), kept.layout.Get(), brush_.Get(),
                            D2D1_DRAW_TEXT_OPTIONS_CLIP);
  }

  // The stand-in for the visualiser: a spectrum of what is playing.
  void draw_spectrum(D2D1_RECT_F area) {
    constexpr unsigned kFftSize = 2048;
    constexpr std::size_t kBars = 64;
    constexpr double kFloorDecibels = -72.0;
    constexpr float kGap = 6.0F;
    constexpr std::uint32_t kLow = 0x2F6FED;
    constexpr std::uint32_t kHigh = 0x8FD3FF;
    constexpr float kLoud = 0.5F;  // bars above half height are drawn brighter
    double now = 0.0;
    if (spectrum_.is_empty() || !spectrum_->get_absolute_time(now) ||
        !spectrum_->get_spectrum_absolute(chunk_, now, kFftSize)) {
      return;
    }
    const std::size_t channels = chunk_.get_channel_count();
    const std::size_t bins = chunk_.get_sample_count();
    if (channels == 0 || bins < kBars) {
      return;
    }
    const audio_sample* data = chunk_.get_data();
    const float bar_width =
        ((area.right - area.left) - (kGap * static_cast<float>(kBars - 1))) / static_cast<float>(kBars);
    for (std::size_t bar = 0; bar < kBars; ++bar) {
      // Bars cover equal ratios of frequency, not equal numbers of bins.
      const auto from =
          static_cast<std::size_t>(std::pow(static_cast<double>(bins), static_cast<double>(bar) / kBars));
      const auto until =
          std::max(from + 1, static_cast<std::size_t>(
                                 std::pow(static_cast<double>(bins), static_cast<double>(bar + 1) / kBars)));
      double peak = 0.0;
      for (std::size_t bin = from; bin < std::min(until, bins); ++bin) {
        for (std::size_t channel = 0; channel < channels; ++channel) {
          // bins x channels samples lie at `data`.
          // A sample is a float on 32-bit builds and a double on 64-bit ones.
          // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic,readability-redundant-casting)
          const auto magnitude = static_cast<double>(std::abs(data[(bin * channels) + channel]));
          peak = std::max(peak, magnitude);
        }
      }
      constexpr double kDecibelsPerDecade = 20.0;
      constexpr double kSmallest = 1e-9;
      const double decibels = kDecibelsPerDecade * std::log10(std::max(peak, kSmallest));
      const auto level =
          static_cast<float>(std::clamp((decibels - kFloorDecibels) / -kFloorDecibels, 0.0, 1.0));
      const float left = area.left + (static_cast<float>(bar) * (bar_width + kGap));
      const float top = area.bottom - ((area.bottom - area.top) * level);
      fill(D2D1::RectF(left, top, left + bar_width, area.bottom), level > kLoud ? kHigh : kLow);
    }
  }

  // The cover, fitted into its square whatever its own shape.
  void draw_cover(D2D1_RECT_F square, std::uint32_t empty_colour) {
    if (cover_ == nullptr) {
      fill(square, empty_colour);
      return;
    }
    const D2D1_SIZE_F size = cover_->GetSize();
    const float side = square.right - square.left;
    const float scale = side / std::max({size.width, size.height, 1.0F});
    const float left = square.left + ((side - (size.width * scale)) / 2);
    const float top = square.top + ((side - (size.height * scale)) / 2);
    canvas_->DrawBitmap(cover_.Get(),
                        D2D1::RectF(left, top, left + (size.width * scale), top + (size.height * scale)),
                        1.0F, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
  }

  // The whole picture, on the 1920x1080 canvas.
  void draw_frame() {
    constexpr std::uint32_t kBackground = 0x0E0F13;
    constexpr std::uint32_t kPanel = 0x16181F;
    constexpr std::uint32_t kBright = 0xF2F4F8;
    constexpr std::uint32_t kText = 0xC9CED8;
    constexpr std::uint32_t kDim = 0x8A91A0;
    const std::uint32_t accent = as_rgb(layout_accent());
    constexpr std::uint32_t kTrack = 0x2A2E39;
    constexpr float kMargin = 60.0F;
    constexpr float kBandTop = 740.0F;
    constexpr float kCoverSize = 240.0F;
    constexpr float kTextLeft = kMargin + kCoverSize + 40.0F;
    constexpr float kTextRight = kCanvasWidth - kMargin;
    constexpr float kCoverTop = kBandTop + 30.0F;
    constexpr float kFirstLineDown = 22.0F;
    // Line heights: title, artist, album, the small lines.
    constexpr std::array<float, 4> kRowHeights{66.0F, 48.0F, 40.0F, 34.0F};
    if (shared_->cover_changed) {
      take_cover();
    }
    fill(D2D1::RectF(0, 0, kCanvasWidth, kBandTop), kBackground);

    // Where the visualiser goes: a hosted one covers this; otherwise the spectrum.
    take_copy_picture();
    if (offline_picture_ != nullptr) {
      canvas_->DrawBitmap(offline_picture_.Get(), kVisualiserArea, 1.0F,
                          D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    } else if (!visualiser_.open()) {
      draw_spectrum(kVisualiserArea);
      label(kProblemPlace, 3, problem_, kVisualiserArea, kDim);
    }

    // The band along the bottom: cover, text, progress.
    fill(D2D1::RectF(0, kBandTop, kCanvasWidth, kCanvasHeight), kPanel);
    draw_cover(D2D1::RectF(kMargin, kCoverTop, kMargin + kCoverSize, kCoverTop + kCoverSize), kTrack);

    float line = kBandTop + kFirstLineDown;
    const auto row = [this, &line](std::size_t which, std::size_t format, std::uint32_t colour,
                                   float height) {
      if (!now_.lines.at(which).empty()) {
        label(which, format, now_.lines.at(which), D2D1::RectF(kTextLeft, line, kTextRight, line + height),
              colour);
        line += height;
      }
    };
    row(kTitleLine, 0, kBright, kRowHeights[0]);
    row(kArtistLine, 1, kText, kRowHeights[1]);
    row(kAlbumLine, 2, kText, kRowHeights[2]);
    row(kDetailLine, 3, kDim, kRowHeights[3]);
    row(kLabelLine, 3, kDim, kRowHeights[3]);
    if (!now_.playing) {
      static const std::wstring nothing = L"Nothing is playing";
      label(kNothingPlace, 1, nothing,
            D2D1::RectF(kTextLeft, kCoverTop, kTextRight, kCoverTop + kRowHeights[0]), kDim);
    }

    // Progress: the times and the format, then the bar (the waveform minibar when hosted).
    constexpr float kPlainBarHeight = 10.0F;
    constexpr float kTimesTop = 986.0F;
    if (!bar_.open()) {
      const float middle = (kBarArea.top + kBarArea.bottom) / 2;
      const D2D1_RECT_F bar = D2D1::RectF(kBarArea.left, middle - (kPlainBarHeight / 2), kBarArea.right,
                                          middle + (kPlainBarHeight / 2));
      fill(bar, kTrack);
      if (now_.length > 0.0) {
        const auto share = static_cast<float>(std::clamp(now_.position / now_.length, 0.0, 1.0));
        fill(D2D1::RectF(bar.left, bar.top, bar.left + ((bar.right - bar.left) * share), bar.bottom), accent);
      }
    }
    const D2D1_RECT_F times = D2D1::RectF(kTextLeft, kTimesTop, kTextRight, kBarArea.top - 2.0F);
    label(kElapsedPlace, 3, now_.elapsed, times, kText);
    label(kTotalPlace, 3, now_.total, times, kText, DWRITE_TEXT_ALIGNMENT_TRAILING);
    label(kFormatLine, 3, now_.lines.at(kFormatLine), times, kDim, DWRITE_TEXT_ALIGNMENT_CENTER);
  }

  // A line of text as last laid out.
  struct Label {
    std::wstring text;
    ComPtr<IDWriteTextLayout> layout;
  };

  std::shared_ptr<Shared> shared_;
  std::array<titleformat_object::ptr, kScripts.size()> scripts_;
  visualisation_stream::ptr spectrum_;
  audio_chunk_impl chunk_;  // kept between pictures so that its memory is reused
  metadb_handle_ptr track_;
  NowPlaying now_;
  int ticks_since_text_ = 0;
  int height_ = kFitWindow;
  GUID chosen_{};  // the visualiser to host; null for the built-in spectrum
  Hosted visualiser_;
  Hosted bar_;                 // the waveform minibar, when installed
  bool hosted_tried_ = false;  // whether they have been started since the window came into view
  std::wstring problem_;       // shown in the visualiser's place if it could not be started
  // Drawing the visualiser as the cast will: by a private copy, fed by us.
  bool as_cast_ = false;
  VisualiserHost offline_;
  HostedFrame offline_frame_;        // its latest picture
  std::uint64_t offline_shown_ = 0;  // the number of the picture now on the graphics card
  double fed_until_ = -1.0;          // the stream time up to which it has been given sound
  audio_chunk_impl feed_chunk_;
  std::vector<float> feed_;
  bool cover_lost_ = false;  // the cover went with the graphics objects and must be fetched again

  ComPtr<ID2D1Factory> factory_;
  ComPtr<ID2D1HwndRenderTarget> target_;
  ComPtr<ID2D1BitmapRenderTarget> frame_;  // only while a resolution is simulated
  ComPtr<ID2D1Bitmap> picture_;            // what `frame_` draws into
  ComPtr<ID2D1SolidColorBrush> brush_;
  ComPtr<ID2D1Bitmap> cover_;
  ComPtr<ID2D1Bitmap> offline_picture_;
  ID2D1RenderTarget* canvas_ = nullptr;  // what is being drawn into, during a paint
  ComPtr<IDWriteFactory> text_factory_;
  std::array<ComPtr<IDWriteTextFormat>, 4> formats_;
  std::array<Label, kPlaces> labels_;
};

// What the right-click menu offers. The output is 1080p, so nothing larger can show
// more.
struct SizeChoice {
  int height;
  const wchar_t* label;
  bool available;
};
constexpr std::array<SizeChoice, 5> kSizes{
    SizeChoice{.height = kFitWindow, .label = L"Sharp (fit to window)", .available = true},
    SizeChoice{.height = 2160, .label = L"As 2160p", .available = false},
    SizeChoice{.height = 1080, .label = L"As 1080p", .available = true},
    SizeChoice{.height = 720, .label = L"As 720p", .available = true},
    SizeChoice{.height = 480, .label = L"As 480p", .available = true}};

Preview* preview_of(HWND window) {
  // The window's own slot.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr)
  return reinterpret_cast<Preview*>(GetWindowLongPtrW(window, GWLP_USERDATA));
}

// A change that affects what is cast applies at once: if the Chromecast output is
// playing, its stream is started again where it is (a seek to the same place), and
// the new stream follows the new settings. A moment of silence, then sound - and
// picture - again. Does nothing unless `affects_cast`.
void restart_cast_stream(bool affects_cast) {
  if (!affects_cast || !chromecast_output_selected()) {
    return;
  }
  const playback_control::ptr playback = playback_control::get();
  if (playback->is_playing() && playback->playback_can_seek()) {
    playback->playback_seek(playback->playback_get_position());
  }
}

void show_menu(HWND window, Preview& preview, POINT at) {
  constexpr std::size_t kSendPicture = 98;
  constexpr std::size_t kAsCast = 99;
  constexpr std::size_t kFirstVisualiser = 100;  // menu numbers from here choose a visualiser
  HMENU menu = CreatePopupMenu();
  if (menu == nullptr) {
    return;
  }
  for (std::size_t index = 0; index < kSizes.size(); ++index) {
    const SizeChoice& choice = kSizes.at(index);
    UINT flags = MF_STRING;
    if (!choice.available) {
      flags |= MF_GRAYED;
    }
    if (choice.height == preview.height()) {
      flags |= MF_CHECKED;
    }
    AppendMenuW(menu, flags, index + 1, choice.label);
  }
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING | (preview.as_cast() ? MF_CHECKED : MF_UNCHECKED), kAsCast,
              L"Draw the visualizer as the cast will (private copy)");
  AppendMenuW(menu, MF_STRING | (video_settings::send_picture() ? MF_CHECKED : MF_UNCHECKED), kSendPicture,
              L"Send the visualizer's picture to the Chromecast (experimental)");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  const std::vector<ElementChoice> visualisers = list_visualisers();
  AppendMenuW(menu, MF_STRING | (preview.chosen() == pfc::guid_null ? MF_CHECKED : MF_UNCHECKED),
              kFirstVisualiser, L"Built-in spectrum");
  for (std::size_t index = 0; index < visualisers.size(); ++index) {
    AppendMenuW(menu, MF_STRING | (preview.chosen() == visualisers.at(index).id ? MF_CHECKED : MF_UNCHECKED),
                kFirstVisualiser + 1 + index, visualisers.at(index).name.c_str());
  }
  const auto chosen = static_cast<std::size_t>(
      TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, window, nullptr));
  DestroyMenu(menu);
  const bool was_sent = video_settings::send_picture();
  if (chosen > kFirstVisualiser && chosen - kFirstVisualiser - 1 < visualisers.size()) {
    preview.choose(visualisers.at(chosen - kFirstVisualiser - 1).id);
    restart_cast_stream(was_sent);
  } else if (chosen == kFirstVisualiser) {
    preview.choose(pfc::guid_null);
    restart_cast_stream(was_sent);
  } else if (chosen == kSendPicture) {
    video_settings::set_send_picture(!was_sent);
    restart_cast_stream(true);
  } else if (chosen == kAsCast) {
    preview.set_as_cast(!preview.as_cast());
  } else if (chosen > 0 && chosen <= kSizes.size()) {
    preview.set_height(kSizes.at(chosen - 1).height);
  }
  InvalidateRect(window, nullptr, FALSE);
}

LRESULT CALLBACK window_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  Preview* preview = preview_of(window);
  switch (message) {
    case WM_CREATE:
      SetTimer(window, kFrameTimer, kFrameMs, nullptr);
      return 0;
    case WM_DESTROY:
      KillTimer(window, kFrameTimer);
      return 0;
    case WM_TIMER:
      if (preview != nullptr) {
        preview->tick(window);
      }
      return 0;
    case WM_SIZE:
      if (preview != nullptr) {
        preview->resize(LOWORD(lparam), HIWORD(lparam));
        InvalidateRect(window, nullptr, FALSE);
      }
      return 0;
    case WM_ERASEBKGND:
      return 1;  // paint() covers everything
    case WM_PAINT:
      if (preview != nullptr) {
        preview->paint(window);
        return 0;
      }
      break;
    case WM_CONTEXTMENU:
      if (preview != nullptr) {
        POINT at{.x = static_cast<short>(LOWORD(lparam)), .y = static_cast<short>(HIWORD(lparam))};
        if (at.x == -1 && at.y == -1) {  // from the keyboard: at the window's corner
          at = POINT{.x = 0, .y = 0};
          ClientToScreen(window, &at);
        }
        show_menu(window, *preview, at);
        return 0;
      }
      break;
    default:
      break;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

void register_window_class() {
  static const ATOM registered = [] {
    WNDCLASSEXW description{};
    description.cbSize = sizeof(description);
    description.lpfnWndProc = window_procedure;
    description.hInstance = core_api::get_my_instance();
    description.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    description.lpszClassName = kWindowClass;
    return RegisterClassExW(&description);
  }();
  (void)registered;
}

// The SDK's service classes and registration macros expand to code this project's
// lint rules would reject.
// NOLINTBEGIN
class PreviewInstance : public ui_element_instance {
 public:
  PreviewInstance(HWND parent, ui_element_instance_callback_ptr callback) : callback_(callback) {
    register_window_class();
    RECT area{};
    GetClientRect(parent, &area);
    window_ = CreateWindowExW(0, kWindowClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, area.right,
                              area.bottom, parent, nullptr, core_api::get_my_instance(), nullptr);
    if (window_ != nullptr) {
      preview_ = std::make_unique<Preview>(window_);
      SetWindowLongPtrW(window_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(preview_.get()));
    }
  }
  ~PreviewInstance() {
    if (window_ != nullptr && IsWindow(window_) != 0) {
      SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
      DestroyWindow(window_);
    }
  }

  HWND get_wnd() override { return window_; }
  void set_configuration(ui_element_config::ptr) override {}
  ui_element_config::ptr get_configuration() override {
    return ui_element_config::g_create_empty(kPreviewGuid);
  }
  GUID get_guid() override { return kPreviewGuid; }
  GUID get_subclass() override { return ui_element_subclass_playback_visualisation; }

 private:
  ui_element_instance_callback_ptr callback_;
  HWND window_ = nullptr;
  std::unique_ptr<Preview> preview_;
};

class PreviewElement : public ui_element_v2 {
 public:
  GUID get_guid() override { return kPreviewGuid; }
  GUID get_subclass() override { return ui_element_subclass_playback_visualisation; }
  void get_name(pfc::string_base& out) override { out = "Chromecast preview"; }
  ui_element_instance_ptr instantiate(HWND parent, ui_element_config::ptr,
                                      ui_element_instance_callback_ptr callback) override {
    return fb2k::service_new<PreviewInstance>(parent, callback);
  }
  ui_element_config::ptr get_default_configuration() override {
    return ui_element_config::g_create_empty(kPreviewGuid);
  }
  ui_element_children_enumerator_ptr enumerate_children(ui_element_config::ptr) override { return nullptr; }
  bool get_description(pfc::string_base& out) override {
    out =
        "Shows the picture that visualizer casting will send to a Chromecast: cover, text, progress and a "
        "visualizer.";
    return true;
  }
  t_uint32 get_flags() override { return KFlagsVisualisation; }
  bool bump() override { return false; }
  bool get_popup_specs(ui_size& size, pfc::string_base& title) override {
    size = ui_size{960, 540};
    title = "Chromecast preview";
    return true;
  }
};

service_factory_single_t<PreviewElement> g_preview_element;
// NOLINTEND

}  // namespace
}  // namespace foc
