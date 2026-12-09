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
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "component/pages/page_ids.h"
#include "component/video/compose/layout_painter.h"
#include "component/video/layout/layout_choice.h"
#include "component/video/preview/ui_cost.h"
#include "core/attributes.h"
#include "layout_colours.h"
#include "pacing/display_pacer.h"
#include "preview_presenter.h"
#include "video_board.h"
#include "video_settings.h"
#include "vis_host.h"

namespace foc {
namespace {

using Microsoft::WRL::ComPtr;

constexpr GUID kPreviewGuid = {0x3b1d9c64, 0x7a25, 0x4e8f, {0xa3, 0x16, 0x5c, 0x90, 0x2e, 0x47, 0xd1, 0x8b}};
constexpr const wchar_t* kWindowClass = L"foo_out_chromecast.preview";
// The pacer's message: paint the next picture now.
constexpr UINT kPictureMessage = WM_APP + 1;
// A preview, not the stream: about 30 pictures a second (a whole number of the
// display's refreshes apart); while nothing moves, two (enough to notice playback).
constexpr int kPicturesPerSecond = 30;
constexpr int kStillPicturesPerSecond = 2;
// The layout around a picture the presenter shows (its clock, its progress): this often.
constexpr int kLayoutPicturesPerSecond = 4;
// The text lines are re-read twice a second.
constexpr std::chrono::milliseconds kTextEvery{500};
// The copy's picture is wanted this long before the paint that shows it.
constexpr std::chrono::milliseconds kCopyReadyBefore{4};
// Nothing played for this long: the copy idles (as the cast's does after 3 s).
constexpr std::chrono::seconds kCopyIdleAfter{3};

// "Draw straight into the window", as opposed to a simulated resolution.
constexpr int kFitWindow = 0;
// (A test aid, unlisted: 1 tells the UI thread's cost every ten seconds - preview/ui_cost.h.)
constexpr const char* kUiCostKey = "foo_out_chromecast.video.preview_ui_cost";

// Shared with the background task that reads covers, so that a result arriving after
// the window has gone, or after the track changed again, is simply dropped.
struct Shared {
  HWND window = nullptr;
  std::uint64_t generation = 0;
  layout::CoverPixels cover;  // waiting to be handed to the graphics card; empty afterwards
  bool cover_changed = false;
};

using layout::CoverPixels;
using layout::kBarArea;
using layout::kCanvasHeight;
using layout::kCanvasWidth;
using layout::kScripts;
using layout::kVisualiserArea;
using layout::NowPlaying;
using layout::wide;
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
      kept_.reset();
    } catch (const std::exception&) {
      instance_.release();
    }
    return instance_.is_valid();
  }

  // The element changes its settings itself (its own menu or dialog) and tells nobody:
  // looked at now and then, and kept when they differ from those last seen - a running
  // cast's copy of the element then takes them over (element_settings_revision).
  void keep_changes() {
    if (instance_.is_empty()) {
      return;
    }
    try {
      const ui_element_config::ptr settings = instance_->get_configuration();
      if (!settings.is_valid()) {
        return;
      }
      const std::span<const std::byte> now(static_cast<const std::byte*>(settings->get_data()),
                                           settings->get_data_size());
      if (kept_ && std::ranges::equal(now, *kept_)) {
        return;
      }
      const bool changed = kept_.has_value();  // (the first look: as it started)
      kept_.emplace(now.begin(), now.end());
      if (changed) {
        fb2k::configStore::get()->setConfigBlob(settings_key(id_).c_str(), settings->get_data(),
                                                settings->get_data_size());
        video_settings::element_settings_revision().fetch_add(1);
      }
    } catch (const std::exception&) {
      kept_.reset();  // its settings could not be read: looked at again next time
    }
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
  std::optional<std::vector<std::byte>> kept_;  // its settings as last seen (keep_changes)
};

class Preview {
 public:
  explicit Preview(HWND window)
      : shared_(std::make_shared<Shared>()),
        pacer_(std::make_unique<DisplayPacer>(window, kPictureMessage, kPicturesPerSecond)) {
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

  [[nodiscard]] preview::UiCost& ui_cost() noexcept FOC_LIFETIMEBOUND { return ui_cost_; }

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
      pacer_->set_rate(kStillPicturesPerSecond);
      if (target_ != nullptr) {
        discard_graphics();
        factory_.Reset();
        restart_hosted();
      }
      return;
    }
    // Moving pictures while something plays; otherwise only a look now and then, and
    // the copy idles (a picture every few seconds, no 1 ms timers) until it plays again.
    const bool moving_now = now_.playing && !now_.paused;
    if (presenter_ != nullptr && !presenter_->working()) {
      presenter_.reset();  // DirectComposition could not be had: drawn here, as before
      VideoBoard::instance().add_event("Preview: the presenter could not show pictures; drawn as before");
    }
    if (presenter_ != nullptr) {
      // The presenter feeds the copy and shows its pictures on its own thread: here only
      // what plays is looked at, and the layout around them repainted, a few times a second.
      pacer_->set_rate(moving_now ? kLayoutPicturesPerSecond : kStillPicturesPerSecond);
      host_elements(window);
      const bool changed = refresh();
      presenter_->set_playing(moving_now, now_.position);
      if (moving_now || changed || shared_->cover_changed || target_ == nullptr) {
        InvalidateRect(window, nullptr, FALSE);
      }
      return;
    }
    pacer_->set_rate(moving_now ? kPicturesPerSecond : kStillPicturesPerSecond);
    if (moving_now) {
      last_moved_ = std::chrono::steady_clock::now();
    }
    offline_.set_idle(!moving_now && std::chrono::steady_clock::now() - last_moved_ >= kCopyIdleAfter);
    // The copy draws the picture for the paint after this one, finished just before it.
    offline_.set_due(pacer_->following() - kCopyReadyBefore);
    host_elements(window);
    if (const auto now = std::chrono::steady_clock::now(); now - settings_looked_at_ >= kLookAtSettingsEvery) {
      settings_looked_at_ = now;
      visualiser_.keep_changes();
    }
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
      if (presenter_ != nullptr) {
        presenter_->place(in_window(kVisualiserArea));
      }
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
      // Its pictures fed and shown from a thread of ours (DirectComposition): none of that
      // a picture on the UI thread.
      presenter_ = std::make_unique<PreviewPresenter>(window, offline_, spectrum_, kPicturesPerSecond, chosen_);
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
    presenter_.reset();  // (before the copy it feeds and reads is stopped)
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
    changed = layout::set_times(now_, playing ? playback->playback_get_position() : 0.0,
                                playing ? playback->playback_get_length() : 0.0) ||
              changed;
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
    if (new_track || std::chrono::steady_clock::now() - text_read_ >= kTextEvery) {
      text_read_ = std::chrono::steady_clock::now();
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
          layout::decode_cover(std::span(static_cast<const std::byte*>(image->data()), image->size()),
                               *found);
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
                  window, D2D1::SizeU(static_cast<UINT32>(client.right), static_cast<UINT32>(client.bottom)),
                  // Never wait for the display on foobar2000's main thread: the pacer
                  // paints just after a refresh, and the compositor shows it at the next.
                  D2D1_PRESENT_OPTIONS_IMMEDIATELY),
              &target_) < 0) {
        return false;
      }
      // One unit is one pixel: the window's size is given in pixels, and the picture
      // has its own fixed size whatever the display's scaling.
      constexpr float kUnscaled = 96.0F;
      target_->SetDpi(kUnscaled, kUnscaled);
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
    return painter_.prepare_text();
  }

  // Gives back everything held on the graphics card.
  void discard_graphics() {
    cover_lost_ = cover_lost_ || painter_.has_cover();
    painter_.forget_target();
    picture_.Reset();
    frame_.Reset();
    offline_picture_.Reset();
    offline_shown_ = 0;
    target_.Reset();
  }

  // Hands a newly decoded cover to the graphics card and lets go of the pixels.
  void take_cover() {
    shared_->cover_changed = false;
    painter_.set_cover(*target_.Get(), shared_->cover);
    shared_->cover = CoverPixels{};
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
      painter_.fill(*canvas_, D2D1::RectF(left, top, left + bar_width, area.bottom),
                    level > kLoud ? kHigh : kLow);
    }
  }

  // The whole picture, on the 1920x1080 canvas: the layout, with the visualiser (or
  // the stand-in spectrum) in its place.
  void draw_frame() {
    constexpr std::uint32_t kDim = 0x8A91A0;
    if (shared_->cover_changed) {
      take_cover();
    }
    take_copy_picture();
    painter_.paint(
        *canvas_, now_,
        [this](D2D1_RECT_F area) {
          // A hosted visualiser covers its place (the presenter's visual, or the copy's
          // picture drawn here); otherwise the spectrum stands in.
          if (presenter_ != nullptr) {
            return;
          }
          if (offline_picture_ != nullptr) {
            canvas_->DrawBitmap(offline_picture_.Get(), area, 1.0F, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
          } else if (!visualiser_.open()) {
            draw_spectrum(area);
            painter_.label(*canvas_, layout::Painter::kProblemPlace, layout::Painter::kSmallest, problem_,
                           area, kDim);
          }
        },
        !bar_.open());
    label_tapped();
  }

  // Showing the cast's own pictures (one instance): said above them, with how far ahead of
  // the TV they are - they are made as the sound is handed over, before the TV plays it.
  void label_tapped() {
    constexpr std::uint32_t kDim = 0x8A91A0;
    constexpr D2D1_RECT_F kAbove{.left = 60.0F, .top = 14.0F, .right = 1860.0F, .bottom = 56.0F};
    const std::optional<double> ahead = presenter_ != nullptr ? presenter_->tapped_ahead() : std::nullopt;
    if (!ahead) {
      return;
    }
    const std::wstring text = *ahead < 0.0 ? std::wstring(L"The TV's picture")
                                           : std::format(L"The TV's picture, {:.0f} s ahead", *ahead);
    painter_.label(*canvas_, layout::Painter::kNotePlace, layout::Painter::kSmallest, text, kAbove, kDim,
                   DWRITE_TEXT_ALIGNMENT_TRAILING);
  }

  preview::UiCost ui_cost_{fb2k::configStore::get()->getConfigInt(kUiCostKey, 0) != 0};
  std::shared_ptr<Shared> shared_;
  std::unique_ptr<DisplayPacer> pacer_;  // the pictures' moments
  std::array<titleformat_object::ptr, kScripts.size()> scripts_;
  visualisation_stream::ptr spectrum_;
  audio_chunk_impl chunk_;  // kept between pictures so that its memory is reused
  metadb_handle_ptr track_;
  NowPlaying now_;
  std::chrono::steady_clock::time_point text_read_;   // the text lines were last read
  std::chrono::steady_clock::time_point last_moved_;  // something last played (unpaused)
  int height_ = kFitWindow;
  GUID chosen_{};  // the visualiser to host; null for the built-in spectrum
  Hosted visualiser_;
  static constexpr std::chrono::seconds kLookAtSettingsEvery{1};
  std::chrono::steady_clock::time_point settings_looked_at_;
  Hosted bar_;                 // the waveform minibar, when installed
  bool hosted_tried_ = false;  // whether they have been started since the window came into view
  std::wstring problem_;       // shown in the visualiser's place if it could not be started
  // Drawing the visualiser as the cast will: by a private copy, fed by us.
  bool as_cast_ = false;
  VisualiserHost offline_;
  // Feeds the copy and shows its pictures, while the preview draws as the cast will
  // (declared after the copy: let go before it).
  std::unique_ptr<PreviewPresenter> presenter_;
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
  ComPtr<ID2D1Bitmap> offline_picture_;
  ID2D1RenderTarget* canvas_ = nullptr;  // what is being drawn into, during a paint
  layout::Painter painter_;              // the layout, as the cast draws it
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
  if (affects_cast) {
    restart_stream_in_place();
  }
}

// The menu's sections (the user, 2026-12-08): fewer than this many choices are a titled section of
// the menu itself, this many or more a submenu - no needless nesting.
constexpr std::size_t kInlineBelow = 8;

// A section's title: a row that cannot be chosen (Windows menus have no headings), after a
// separator unless it is the first.
void add_title(HMENU menu, const wchar_t* title) {
  if (GetMenuItemCount(menu) > 0) {
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  }
  AppendMenuW(menu, MF_STRING | MF_DISABLED, 0, title);
}

// One of a section's choices: a dot (a radio mark) when it is the one chosen.
void add_choice(HMENU menu, std::size_t id, const wchar_t* label, bool chosen, bool enabled) {
  AppendMenuW(menu, MF_STRING | (enabled ? MF_ENABLED : MF_GRAYED), id, label);
  if (chosen) {
    const auto number = static_cast<UINT>(id);
    CheckMenuRadioItem(menu, number, number, number, MF_BYCOMMAND);
  }
}

// A switch: a check mark when on.
void add_switch(HMENU menu, std::size_t id, const wchar_t* label, bool on) {
  AppendMenuW(menu, MF_STRING | (on ? MF_CHECKED : MF_UNCHECKED), id, label);
}

// A section of `count` choices: titled in the menu itself, or (kInlineBelow or more) a submenu
// under its title. Returns the menu its choices go in.
HMENU add_section(HMENU menu FOC_LIFETIMEBOUND, const wchar_t* title, std::size_t count) {
  if (count < kInlineBelow) {
    add_title(menu, title);
    return menu;
  }
  HMENU submenu = CreatePopupMenu();
  if (submenu == nullptr) {
    add_title(menu, title);
    return menu;
  }
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  // (The submenu goes with the menu: DestroyMenu destroys both.)
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(submenu), title);
  return submenu;
}

// The layout as the menu changes it: kept, and a playing cast restarted where it is to take it
// (as the Layout page's Apply does). Nothing if it is the same.
void change_layout(const layout::LayoutChoice& before, const layout::LayoutChoice& after) {
  if (after == before) {
    return;
  }
  layout::save_layout_choice(after);
  restart_cast_stream(video_settings::send_picture());
}

void show_menu(HWND window, Preview& preview, POINT at) {
  constexpr std::size_t kNowPlaying = 80;
  constexpr std::size_t kTimeline = 81;
  constexpr std::size_t kTextBeside = 82;
  constexpr std::size_t kTextOver = 83;
  constexpr std::size_t kFlat = 84;
  constexpr std::size_t kCases = 85;
  constexpr std::size_t kLayoutSettings = 86;
  constexpr std::size_t kSendPicture = 98;
  constexpr std::size_t kAsCast = 99;
  constexpr std::size_t kFirstVisualiser = 100;  // menu numbers from here choose a visualiser
  HMENU menu = CreatePopupMenu();
  if (menu == nullptr) {
    return;
  }
  const layout::LayoutChoice kept = layout::layout_choice();
  const bool timeline = kept.timeline;
  add_title(menu, L"Layout");
  add_choice(menu, kNowPlaying, L"Now playing", !timeline, true);
  add_choice(menu, kTimeline, L"Timeline", timeline, true);
  add_title(menu, L"Text");
  const bool fill = kept.place == video::layout::CoverPlace::Fill;  // (always over)
  add_choice(menu, kTextBeside, L"Beside", !kept.text_on_cover(), timeline && !fill);
  add_choice(menu, kTextOver, L"Over", kept.text_on_cover(), timeline && !fill);
  add_title(menu, L"Covers");
  add_choice(menu, kFlat, L"Flat", !kept.cases, timeline);
  add_choice(menu, kCases, L"Cases", kept.cases, timeline);
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kLayoutSettings, L"Layout settings…");

  const std::vector<ElementChoice> visualisers = list_visualisers();
  HMENU section = add_section(menu, L"Visualizer", visualisers.size() + 1);
  add_choice(section, kFirstVisualiser, L"Built-in spectrum", preview.chosen() == pfc::guid_null, true);
  for (std::size_t index = 0; index < visualisers.size(); ++index) {
    add_choice(section, kFirstVisualiser + 1 + index, visualisers.at(index).name.c_str(),
               preview.chosen() == visualisers.at(index).id, true);
  }
  add_switch(menu, kAsCast, L"Draw the visualizer as the cast will (private copy)", preview.as_cast());

  section = add_section(menu, L"Size", kSizes.size());
  for (std::size_t index = 0; index < kSizes.size(); ++index) {
    const SizeChoice& choice = kSizes.at(index);
    add_choice(section, index + 1, choice.label, choice.height == preview.height(), choice.available);
  }

  add_title(menu, L"Cast");
  add_switch(menu, kSendPicture, L"Send the visualizer's picture to the Chromecast",
             video_settings::send_picture());
  const auto chosen = static_cast<std::size_t>(
      TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, window, nullptr));
  DestroyMenu(menu);
  const bool was_sent = video_settings::send_picture();
  layout::LayoutChoice changed = kept;
  if (chosen >= kNowPlaying && chosen <= kCases) {
    changed.timeline = chosen == kTimeline || (chosen != kNowPlaying && changed.timeline);
    changed.text_over = chosen == kTextOver || (chosen != kTextBeside && changed.text_over);
    changed.cases = chosen == kCases || (chosen != kFlat && changed.cases);
    change_layout(kept, changed);
  } else if (chosen == kLayoutSettings) {
    ui_control::get()->show_preferences(pages::kLayoutPage);
  } else if (chosen > kFirstVisualiser && chosen - kFirstVisualiser - 1 < visualisers.size()) {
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

// (A test aid: posted to the preview, it chooses the next visualizer as its menu would -
// the sandbox's scripts switch with it, no menu needed. Registered by name:
// "foo_out_chromecast.preview.next_visualizer"; wParam 1: the previous one.)
UINT next_visualizer_message() {
  static const UINT message = RegisterWindowMessageW(L"foo_out_chromecast.preview.next_visualizer");
  return message;
}

void choose_next_visualizer(Preview& preview, bool previous) {
  const std::vector<ElementChoice> visualisers = list_visualisers();
  // The built-in spectrum first (null), then each in the menu's order.
  std::size_t now = 0;
  for (std::size_t index = 0; index < visualisers.size(); ++index) {
    if (visualisers.at(index).id == preview.chosen()) {
      now = index + 1;
    }
  }
  const std::size_t count = visualisers.size() + 1;
  const std::size_t next = previous ? (now + count - 1) % count : (now + 1) % count;
  const bool was_sent = video_settings::send_picture();
  preview.choose(next == 0 ? pfc::guid_null : visualisers.at(next - 1).id);
  restart_cast_stream(was_sent);
}

LRESULT CALLBACK window_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  Preview* preview = preview_of(window);
  if (message == next_visualizer_message() && message != 0) {
    if (preview != nullptr) {
      choose_next_visualizer(*preview, wparam == 1);
      InvalidateRect(window, nullptr, FALSE);
    }
    return 0;
  }
  switch (message) {
    case kPictureMessage:
      if (preview != nullptr) {
        const preview::UiCost::Timed timed(preview->ui_cost());
        preview->tick(window);
        UpdateWindow(window);  // painted now, just after the refresh, not later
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
        const preview::UiCost::Timed timed(preview->ui_cost());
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
