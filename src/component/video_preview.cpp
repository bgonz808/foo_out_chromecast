// "Chromecast preview": the picture that visualiser casting will send, drawn live in
// a foobar2000 window - View > Visualizations > Chromecast preview, or as a panel in
// a layout. It exists so that the layout can be designed and judged on the PC,
// without a device.
//
// What it draws today: the layout (cover, the text lines, elapsed and total time, a
// progress bar) from what foobar2000 is playing, with a simple spectrum standing in
// for the visualiser. The text lines come from title-formatting scripts.
//
// The picture is drawn at a chosen size (1080p, 720p, 480p; right-click) into an
// off-screen target and then fitted to the window, so that what is seen has the
// resolution it would have on the device. It keeps no frames: each one is drawn,
// shown and forgotten. Nothing is drawn while the window is not visible, and the
// window, its timer and its graphics objects exist only while the element does.
#include <SDK/foobar2000.h>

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
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/attributes.h"

namespace foc {
namespace {

using Microsoft::WRL::ComPtr;

constexpr GUID kPreviewGuid = {0x3b1d9c64, 0x7a25, 0x4e8f, {0xa3, 0x16, 0x5c, 0x90, 0x2e, 0x47, 0xd1, 0x8b}};
// IDWriteFactory's identifier. Its header offers it only through a compiler extension.
constexpr GUID kTextFactoryId = {
    0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};
constexpr const wchar_t* kWindowClass = L"foo_out_chromecast.preview";
constexpr UINT_PTR kFrameTimer = 1;
constexpr UINT kFrameMs = 33;         // about 30 pictures a second: a preview, not the stream
constexpr int kTextEveryFrames = 15;  // the text lines are re-read twice a second

// The layout is designed on a 1920x1080 canvas and scaled to the size drawn.
constexpr float kCanvasWidth = 1920.0F;
constexpr float kCanvasHeight = 1080.0F;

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
// Which script is which line.
constexpr std::size_t kTitleLine = 0;
constexpr std::size_t kArtistLine = 1;
constexpr std::size_t kAlbumLine = 2;
constexpr std::size_t kDetailLine = 3;
constexpr std::size_t kLabelLine = 4;
constexpr std::size_t kFormatLine = 5;
constexpr int kDefaultHeight = 1080;

std::wstring wide(std::string_view text) {
  if (text.empty()) {
    return {};
  }
  const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(static_cast<std::size_t>(std::max(length, 0)), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length);
  return out;
}

std::wstring clock_text(double seconds) {
  constexpr int kSecondsPerMinute = 60;
  const int whole = static_cast<int>(std::max(seconds, 0.0));
  return std::format(L"{}:{:02}", whole / kSecondsPerMinute, whole % kSecondsPerMinute);
}

// What is playing, as the layout needs it.
struct NowPlaying {
  std::array<std::wstring, kScripts.size()> lines;
  double position = 0.0;
  double length = 0.0;
  bool playing = false;
};

// A cover on its way from a background thread to the window that asked for it.
struct CoverRequest {
  std::vector<std::byte> bytes;
  std::uint64_t generation = 0;
};

// Shared with the background task that reads covers, so that a result arriving after
// the window has gone, or after the track changed again, is simply dropped.
struct Shared {
  HWND window = nullptr;
  std::uint64_t generation = 0;
  std::vector<std::byte> cover;  // the encoded picture file, as stored
  bool cover_changed = false;
};

class Preview {
 public:
  explicit Preview(HWND window) : shared_(std::make_shared<Shared>()) {
    shared_->window = window;
    for (std::size_t index = 0; index < kScripts.size(); ++index) {
      titleformat_compiler::get()->compile_safe(scripts_.at(index), kScripts.at(index));
    }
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
    frame_.Reset();  // drawn at another size from now on
  }

  // One tick of the timer: re-read what is playing; ask for a repaint.
  void tick(HWND window) {
    if (IsWindowVisible(window) == 0 || IsIconic(GetAncestor(window, GA_ROOT)) != 0) {
      return;  // nobody can see it: no work
    }
    refresh();
    InvalidateRect(window, nullptr, FALSE);
  }

  void paint(HWND window) {
    PAINTSTRUCT state{};
    BeginPaint(window, &state);
    if (prepare(window)) {
      draw_frame();
      RECT client{};
      GetClientRect(window, &client);
      target_->BeginDraw();
      target_->Clear(D2D1::ColorF(0x000000));
      ComPtr<ID2D1Bitmap> picture;
      if (frame_->GetBitmap(&picture) >= 0 && picture != nullptr) {
        // Fitted to the window, keeping 16:9; black bars take up any difference.
        const auto width = static_cast<float>(client.right);
        const auto height = static_cast<float>(client.bottom);
        const float scale = std::min(width / kCanvasWidth, height / kCanvasHeight);
        const float fitted_width = kCanvasWidth * scale;
        const float fitted_height = kCanvasHeight * scale;
        const float left = (width - fitted_width) / 2;
        const float top = (height - fitted_height) / 2;
        target_->DrawBitmap(picture.Get(), D2D1::RectF(left, top, left + fitted_width, top + fitted_height),
                            1.0F, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
      }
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
  // ---- what is playing

  void refresh() {
    const playback_control::ptr playback = playback_control::get();
    now_.playing = playback->is_playing();
    now_.position = now_.playing ? playback->playback_get_position() : 0.0;
    now_.length = now_.playing ? playback->playback_get_length() : 0.0;
    metadb_handle_ptr track;
    if (!playback->get_now_playing(track)) {
      track.release();
    }
    const bool changed = track != track_;
    if (changed) {
      track_ = track;
      request_cover();
    }
    if (changed || ++frames_since_text_ >= kTextEveryFrames) {
      frames_since_text_ = 0;
      for (std::size_t index = 0; index < kScripts.size(); ++index) {
        pfc::string8 text;
        if (now_.playing && scripts_.at(index).is_valid()) {
          playback->playback_format_title(nullptr, text, scripts_.at(index), nullptr,
                                          playback_control::display_level_all);
        }
        now_.lines.at(index) = wide(std::string_view(text.c_str(), text.length()));
      }
    }
  }

  // Reads the track's front cover on a background thread: a cover on a slow drive
  // must not hold up the window.
  void request_cover() {
    const std::uint64_t generation = ++shared_->generation;
    shared_->cover.clear();
    shared_->cover_changed = true;
    if (track_.is_empty()) {
      return;
    }
    fb2k::splitTask([shared = shared_, track = track_, generation] {
      const auto found = std::make_shared<CoverRequest>();
      found->generation = generation;
      try {
        const album_art_extractor_instance_v2::ptr extractor = album_art_manager_v2::get()->open(
            pfc::list_single(track), pfc::list_single(album_art_ids::cover_front), fb2k::noAbort);
        const album_art_data_ptr image = extractor->query(album_art_ids::cover_front, fb2k::noAbort);
        if (image.is_valid() && image->size() > 0) {
          const std::span<const std::byte> bytes(static_cast<const std::byte*>(image->data()), image->size());
          found->bytes.assign(bytes.begin(), bytes.end());
        }
      } catch (const std::exception&) {
        found->bytes.clear();  // no cover, or it cannot be read: the layout shows none
      }
      fb2k::inMainThread([shared, found] {
        if (shared->window == nullptr || shared->generation != found->generation) {
          return;  // the window has gone, or another track has started since
        }
        shared->cover = std::move(found->bytes);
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
      frame_.Reset();
    }
    if (frame_ == nullptr) {
      // The picture's own target, at the size chosen: what is seen has that
      // resolution, whatever the window's size.
      const auto height = static_cast<UINT32>(height_);
      const auto width = static_cast<UINT32>((static_cast<float>(height_) * kCanvasWidth) / kCanvasHeight);
      const D2D1_SIZE_F canvas = D2D1::SizeF(kCanvasWidth, kCanvasHeight);
      const D2D1_SIZE_U pixels = D2D1::SizeU(width, height);
      if (target_->CreateCompatibleRenderTarget(&canvas, &pixels, nullptr,
                                                D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE, &frame_) < 0) {
        return false;
      }
      brush_.Reset();
      cover_.Reset();
      shared_->cover_changed = true;
    }
    if (brush_ == nullptr && frame_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush_) < 0) {
      return false;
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

  void discard_graphics() {
    cover_.Reset();
    brush_.Reset();
    frame_.Reset();
    target_.Reset();
  }

  // Decodes the cover file, scaled down to what the layout shows: a 3000x3000 cover
  // would otherwise sit on the graphics card at 36 MB.
  void decode_cover() {
    constexpr UINT kCoverPixels = 512;
    shared_->cover_changed = false;
    cover_.Reset();
    if (shared_->cover.empty()) {
      return;
    }
    ComPtr<IWICImagingFactory> imaging;
    void* created = nullptr;
    if (CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                         &created) < 0 ||
        created == nullptr) {
      return;
    }
    imaging.Attach(static_cast<IWICImagingFactory*>(created));
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> source;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    // The picture file's bytes, as the decoder takes them.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    auto* bytes = reinterpret_cast<BYTE*>(shared_->cover.data());
    if (imaging->CreateStream(&stream) < 0 ||
        stream->InitializeFromMemory(bytes, static_cast<DWORD>(shared_->cover.size())) < 0 ||
        imaging->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder) <
            0 ||
        decoder->GetFrame(0, &source) < 0 || imaging->CreateBitmapScaler(&scaler) < 0 ||
        scaler->Initialize(source.Get(), kCoverPixels, kCoverPixels, WICBitmapInterpolationModeFant) < 0 ||
        imaging->CreateFormatConverter(&converter) < 0 ||
        converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
                              0.0, WICBitmapPaletteTypeMedianCut) < 0) {
      return;
    }
    (void)frame_->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &cover_);
  }

  void fill(D2D1_RECT_F area, std::uint32_t colour, float opacity = 1.0F) {
    brush_->SetColor(D2D1::ColorF(colour, opacity));
    frame_->FillRectangle(area, brush_.Get());
  }

  void text(std::size_t format, const std::wstring& what, D2D1_RECT_F area, std::uint32_t colour,
            DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_LEADING) {
    if (what.empty()) {
      return;
    }
    formats_.at(format)->SetTextAlignment(alignment);
    brush_->SetColor(D2D1::ColorF(colour));
    frame_->DrawTextW(what.c_str(), static_cast<UINT32>(what.size()), formats_.at(format).Get(), area,
                      brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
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
    audio_chunk_impl chunk;
    if (spectrum_.is_empty() || !spectrum_->get_absolute_time(now) ||
        !spectrum_->get_spectrum_absolute(chunk, now, kFftSize)) {
      return;
    }
    const std::size_t channels = chunk.get_channel_count();
    const std::size_t bins = chunk.get_sample_count();
    if (channels == 0 || bins < kBars) {
      return;
    }
    const audio_sample* data = chunk.get_data();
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

  // The whole picture, on the 1920x1080 canvas.
  void draw_frame() {
    constexpr std::uint32_t kBackground = 0x0E0F13;
    constexpr std::uint32_t kPanel = 0x16181F;
    constexpr std::uint32_t kBright = 0xF2F4F8;
    constexpr std::uint32_t kText = 0xC9CED8;
    constexpr std::uint32_t kDim = 0x8A91A0;
    constexpr std::uint32_t kAccent = 0x4C8DF6;
    constexpr std::uint32_t kTrack = 0x2A2E39;
    constexpr float kMargin = 60.0F;
    constexpr float kBandTop = 740.0F;
    constexpr float kCoverSize = 240.0F;
    constexpr float kTextLeft = kMargin + kCoverSize + 40.0F;
    constexpr float kTextRight = kCanvasWidth - kMargin;
    constexpr float kGapAboveBand = 40.0F;
    constexpr float kCoverTop = kBandTop + 30.0F;
    constexpr float kFirstLineDown = 22.0F;
    // Line heights: title, artist, album, the small lines.
    constexpr std::array<float, 4> kRowHeights{66.0F, 48.0F, 40.0F, 34.0F};
    if (shared_->cover_changed) {
      decode_cover();
    }
    frame_->BeginDraw();
    frame_->Clear(D2D1::ColorF(kBackground));

    // Where the visualiser goes.
    draw_spectrum(D2D1::RectF(kMargin, kMargin, kCanvasWidth - kMargin, kBandTop - kGapAboveBand));

    // The band along the bottom: cover, text, progress.
    fill(D2D1::RectF(0, kBandTop, kCanvasWidth, kCanvasHeight), kPanel);
    const D2D1_RECT_F cover_area =
        D2D1::RectF(kMargin, kCoverTop, kMargin + kCoverSize, kCoverTop + kCoverSize);
    if (cover_ != nullptr) {
      frame_->DrawBitmap(cover_.Get(), cover_area, 1.0F, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    } else {
      fill(cover_area, kTrack);
    }

    float line = kBandTop + kFirstLineDown;
    const auto row = [this, &line](std::size_t format, const std::wstring& what, std::uint32_t colour,
                                   float height) {
      if (!what.empty()) {
        text(format, what, D2D1::RectF(kTextLeft, line, kTextRight, line + height), colour);
        line += height;
      }
    };
    row(0, now_.lines.at(kTitleLine), kBright, kRowHeights[0]);
    row(1, now_.lines.at(kArtistLine), kText, kRowHeights[1]);
    row(2, now_.lines.at(kAlbumLine), kText, kRowHeights[2]);
    row(3, now_.lines.at(kDetailLine), kDim, kRowHeights[3]);
    row(3, now_.lines.at(kLabelLine), kDim, kRowHeights[3]);
    if (!now_.playing) {
      text(1, L"Nothing is playing",
           D2D1::RectF(kTextLeft, kCoverTop, kTextRight, kCoverTop + kRowHeights[0]), kDim);
    }

    // Progress: the bar (the waveform bar's place, later), the times, the format.
    constexpr float kBarTop = 1034.0F;
    constexpr float kBarHeight = 10.0F;
    constexpr float kTimesTop = 992.0F;
    const D2D1_RECT_F bar = D2D1::RectF(kTextLeft, kBarTop, kTextRight, kBarTop + kBarHeight);
    fill(bar, kTrack);
    if (now_.length > 0.0) {
      const auto share = static_cast<float>(std::clamp(now_.position / now_.length, 0.0, 1.0));
      fill(D2D1::RectF(bar.left, bar.top, bar.left + ((bar.right - bar.left) * share), bar.bottom), kAccent);
    }
    const D2D1_RECT_F times = D2D1::RectF(kTextLeft, kTimesTop, kTextRight, kBarTop - 4.0F);
    if (now_.playing) {
      text(3, clock_text(now_.position), times, kText);
      text(3, now_.length > 0.0 ? clock_text(now_.length) : std::wstring(L"live"), times, kText,
           DWRITE_TEXT_ALIGNMENT_TRAILING);
      text(3, now_.lines.at(kFormatLine), times, kDim, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    (void)frame_->EndDraw();
  }

  std::shared_ptr<Shared> shared_;
  std::array<titleformat_object::ptr, kScripts.size()> scripts_;
  visualisation_stream::ptr spectrum_;
  metadb_handle_ptr track_;
  NowPlaying now_;
  int frames_since_text_ = 0;
  int height_ = kDefaultHeight;

  ComPtr<ID2D1Factory> factory_;
  ComPtr<ID2D1HwndRenderTarget> target_;
  ComPtr<ID2D1BitmapRenderTarget> frame_;
  ComPtr<ID2D1SolidColorBrush> brush_;
  ComPtr<ID2D1Bitmap> cover_;
  ComPtr<IDWriteFactory> text_factory_;
  std::array<ComPtr<IDWriteTextFormat>, 4> formats_;
};

// The picture sizes offered. The output is 1080p, so nothing larger can show more.
struct SizeChoice {
  int height;
  const wchar_t* label;
  bool available;
};
constexpr std::array<SizeChoice, 4> kSizes{SizeChoice{.height = 2160, .label = L"2160p", .available = false},
                                           SizeChoice{.height = 1080, .label = L"1080p", .available = true},
                                           SizeChoice{.height = 720, .label = L"720p", .available = true},
                                           SizeChoice{.height = 480, .label = L"480p", .available = true}};

Preview* preview_of(HWND window) {
  // The window's own slot.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr)
  return reinterpret_cast<Preview*>(GetWindowLongPtrW(window, GWLP_USERDATA));
}

void choose_size(HWND window, Preview& preview, POINT at) {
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
  const int chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, window, nullptr);
  DestroyMenu(menu);
  if (chosen > 0) {
    preview.set_height(kSizes.at(static_cast<std::size_t>(chosen) - 1).height);
    InvalidateRect(window, nullptr, FALSE);
  }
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
        choose_size(window, *preview, at);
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
        "Shows the picture that visualiser casting will send to a Chromecast: cover, text, progress and a "
        "visualiser.";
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
