#include "layout_painter.h"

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
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "component/video/layout_colours.h"

namespace foc::layout {

using Microsoft::WRL::ComPtr;

namespace {

// The layout, on the 1920x1080 canvas.
constexpr std::uint32_t kBackground = 0x0E0F13;
constexpr std::uint32_t kPanel = 0x16181F;
constexpr std::uint32_t kBright = 0xF2F4F8;
constexpr std::uint32_t kText = 0xC9CED8;
constexpr std::uint32_t kDim = 0x8A91A0;
constexpr std::uint32_t kTrack = 0x2A2E39;
constexpr float kMargin = 60.0F;
constexpr float kBandTop = 740.0F;
constexpr float kCoverSize = video::layout::band::kClassicCover;
constexpr float kTextLeft = kMargin + kCoverSize + 40.0F;
constexpr float kTextRight = kCanvasWidth - kMargin;
constexpr float kCoverTop = kBandTop + 30.0F;
constexpr float kFirstLineDown = 22.0F;
constexpr float kTimesTop = 986.0F;
constexpr float kPlainBarHeight = 10.0F;
constexpr D2D1_RECT_F kTimesArea{
    .left = kTextLeft, .top = kTimesTop, .right = kTextRight, .bottom = kBarArea.top - 2.0F};
constexpr float kBarMiddle = (kBarArea.top + kBarArea.bottom) / 2;
constexpr D2D1_RECT_F kPlainBar{.left = kBarArea.left,
                                .top = kBarMiddle - (kPlainBarHeight / 2),
                                .right = kBarArea.right,
                                .bottom = kBarMiddle + (kPlainBarHeight / 2)};

// IDWriteFactory's identifier. Its header offers it only through a compiler extension.
constexpr GUID kTextFactoryId = {
    0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};

// Which script is which line. Each is also the number of the place its text is kept.
constexpr std::size_t kTitleLine = 0;
constexpr std::size_t kArtistLine = 1;
constexpr std::size_t kAlbumLine = 2;
constexpr std::size_t kDetailLine = 3;
constexpr std::size_t kLabelLine = 4;
constexpr std::size_t kAudioLine = 5;

}  // namespace

std::wstring wide(std::string_view text) {
  if (text.empty()) {
    return {};
  }
  const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(static_cast<std::size_t>(std::max(length, 0)), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length);
  return out;
}

void clock_text(int seconds, std::wstring& out) {
  constexpr int kSecondsPerMinute = 60;
  // Written in place, then into `out`'s own memory: once a second, and (std::format
  // asks for a string of its own each time) no allocation for it.
  std::array<wchar_t, 32> text{};
  const auto written = std::format_to_n(text.data(), text.size(), L"{}:{:02}", seconds / kSecondsPerMinute,
                                        seconds % kSecondsPerMinute);
  out.assign(text.data(), std::min<std::size_t>(static_cast<std::size_t>(written.size), text.size()));
}

bool set_times(NowPlaying& now, double position, double length) {
  bool changed = false;
  now.position = now.playing ? position : 0.0;
  now.length = now.playing ? length : 0.0;
  const int second = now.playing ? static_cast<int>(now.position) : -1;
  if (second != now.second) {
    now.second = second;
    if (second >= 0) {
      clock_text(second, now.elapsed);
    } else {
      now.elapsed.clear();
    }
    changed = true;
  }
  const int total_second = now.playing ? static_cast<int>(now.length) : -1;
  if (total_second != now.total_second) {
    now.total_second = total_second;
    if (total_second > 0) {
      clock_text(total_second, now.total);
    } else {
      now.total.assign(now.playing ? L"live" : L"");
    }
    changed = true;
  }
  return changed;
}

// The bytes are read in place, not copied.
void decode_cover(std::span<const std::byte> file, CoverPixels& out) {
  if (file.empty()) {
    return;
  }
  // This thread may or may not have COM set up; set it up for the time being.
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  {
    void* created = nullptr;
    if (CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                         &created) >= 0 &&
        created != nullptr) {
      ComPtr<IWICImagingFactory> imaging;
      imaging.Attach(static_cast<IWICImagingFactory*>(created));
      decode_cover(*imaging.Get(), file, out);
    }
  }
  if (com >= 0) {
    CoUninitialize();
  }
}

void decode_cover(IWICImagingFactory& imaging, std::span<const std::byte> file, CoverPixels& out,
                  UINT longest_side, bool ground) {
  const UINT most = std::max(1U, longest_side);
  constexpr UINT kBytesPerPixel = 4;
  if (file.empty()) {
    return;
  }
  {
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> source;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    // The decoder takes the bytes as writable but only reads them.
    // NOLINTBEGIN(cppcoreguidelines-pro-type-const-cast,cppcoreguidelines-pro-type-reinterpret-cast)
    auto* bytes = const_cast<BYTE*>(reinterpret_cast<const BYTE*>(file.data()));
    // NOLINTEND(cppcoreguidelines-pro-type-const-cast,cppcoreguidelines-pro-type-reinterpret-cast)
    UINT width = 0;
    UINT height = 0;
    if (imaging.CreateStream(&stream) >= 0 &&
        stream->InitializeFromMemory(bytes, static_cast<DWORD>(file.size())) >= 0 &&
        imaging.CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder) >=
            0 &&
        decoder->GetFrame(0, &source) >= 0 && source->GetSize(&width, &height) >= 0 && width > 0 &&
        height > 0) {
      const UINT longest = std::max(width, height);
      const UINT scaled_width = longest > most ? std::max(1U, (width * most) / longest) : width;
      const UINT scaled_height = longest > most ? std::max(1U, (height * most) / longest) : height;
      std::vector<BYTE> pixels(static_cast<std::size_t>(scaled_width) * scaled_height * kBytesPerPixel);
      if (imaging.CreateBitmapScaler(&scaler) >= 0 &&
          scaler->Initialize(source.Get(), scaled_width, scaled_height, WICBitmapInterpolationModeFant) >=
              0 &&
          imaging.CreateFormatConverter(&converter) >= 0 &&
          converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
                                0.0, WICBitmapPaletteTypeMedianCut) >= 0 &&
          converter->CopyPixels(nullptr, scaled_width * kBytesPerPixel, static_cast<UINT>(pixels.size()),
                                pixels.data()) >= 0) {
        out.pixels = std::move(pixels);
        out.width = scaled_width;
        out.height = scaled_height;
        if (ground) {
          auto made = std::make_shared<CoverGround>();
          const std::span<const std::byte> decoded = std::as_bytes(std::span(out.pixels));
          video::layout::make_backdrop(decoded, scaled_width, scaled_height, scaled_width * kBytesPerPixel,
                                       made->backdrop);
          video::layout::fill_bright_grid(decoded, scaled_width, scaled_height, scaled_width * kBytesPerPixel,
                                          made->bright);
          made->accent =
              video::layout::art_accent(decoded, scaled_width, scaled_height, scaled_width * kBytesPerPixel);
          out.ground = std::move(made);
        }
      }
    }
  }
}

bool Painter::prepare_text() {
  if (text_factory_ != nullptr) {
    return true;
  }
  ComPtr<IUnknown> made;
  if (DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, kTextFactoryId, &made) < 0 ||
      made.As(&text_factory_) < 0) {
    return false;
  }
  constexpr std::array<float, kSmallest + 1> kSizes{48.0F, 35.0F, 29.0F, 25.0F};
  constexpr std::array<DWRITE_FONT_WEIGHT, kSmallest + 1> kWeights{
      DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_WEIGHT_NORMAL,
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

void Painter::forget_target() {
  brush_.Reset();
  cover_.Reset();
}

void Painter::set_cover(ID2D1RenderTarget& target, const CoverPixels& cover) {
  constexpr UINT kBytesPerPixel = 4;
  cover_.Reset();
  if (!cover.pixels.empty()) {
    (void)target.CreateBitmap(
        D2D1::SizeU(cover.width, cover.height), cover.pixels.data(), cover.width * kBytesPerPixel,
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
        &cover_);
  }
}

bool Painter::brush(ID2D1RenderTarget& canvas) {
  return brush_ != nullptr || canvas.CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush_) >= 0;
}

void Painter::fill(ID2D1RenderTarget& canvas, D2D1_RECT_F area, std::uint32_t colour) {
  if (!brush(canvas)) {
    return;
  }
  brush_->SetColor(D2D1::ColorF(colour));
  canvas.FillRectangle(area, brush_.Get());
}

void Painter::ground(ID2D1RenderTarget& canvas, D2D1_RECT_F area, std::uint32_t colour) {
  if (!over_visual_) {
    fill(canvas, area, colour);
    return;
  }
  canvas.PushAxisAlignedClip(area, D2D1_ANTIALIAS_MODE_ALIASED);
  canvas.Clear(D2D1::ColorF(0, 0.0F));
  canvas.PopAxisAlignedClip();
  if (colour != kBackground && ground_share_ > 0.0F && brush(canvas)) {
    brush_->SetColor(D2D1::ColorF(colour, ground_share_));
    canvas.FillRectangle(area, brush_.Get());
  }
}

void Painter::label(ID2D1RenderTarget& canvas, std::size_t place, std::size_t format,
                    const std::wstring& what, D2D1_RECT_F area, std::uint32_t colour,
                    DWRITE_TEXT_ALIGNMENT alignment) {
  if (what.empty() || text_factory_ == nullptr || !brush(canvas)) {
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
  canvas.DrawTextLayout(D2D1::Point2F(area.left, area.top), kept.layout.Get(), brush_.Get(),
                        D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

// The cover, fitted into its square whatever its own shape.
void Painter::draw_cover(ID2D1RenderTarget& canvas, D2D1_RECT_F square, std::uint32_t empty_colour) {
  if (cover_ == nullptr) {
    fill(canvas, square, empty_colour);
    return;
  }
  const D2D1_SIZE_F size = cover_->GetSize();
  const float side = square.right - square.left;
  const float scale = side / std::max({size.width, size.height, 1.0F});
  const float left = square.left + ((side - (size.width * scale)) / 2);
  const float top = square.top + ((side - (size.height * scale)) / 2);
  canvas.DrawBitmap(cover_.Get(),
                    D2D1::RectF(left, top, left + (size.width * scale), top + (size.height * scale)), 1.0F,
                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
}

void Painter::paint(ID2D1RenderTarget& canvas, const NowPlaying& now,
                    const std::function<void(D2D1_RECT_F)>& visualiser, bool own_bar) {
  const std::uint32_t accent = as_rgb(layout_accent());
  // Line heights: title, artist, album, the small lines.
  constexpr std::array<float, 4> kRowHeights{66.0F, 48.0F, 40.0F, 34.0F};
  ground(canvas, D2D1::RectF(0, 0, kCanvasWidth, kBandTop), kBackground);
  visualiser(kVisualiserArea);

  // The band along the bottom: cover, text, progress.
  ground(canvas, D2D1::RectF(0, kBandTop, kCanvasWidth, kCanvasHeight), kPanel);
  draw_cover(canvas, D2D1::RectF(kMargin, kCoverTop, kMargin + kCoverSize, kCoverTop + kCoverSize), kTrack);

  float line = kBandTop + kFirstLineDown;
  const auto row = [this, &canvas, &now, &line](std::size_t which, std::size_t format, std::uint32_t colour,
                                                float height) {
    if (!now.lines.at(which).empty()) {
      label(canvas, which, format, now.lines.at(which),
            D2D1::RectF(kTextLeft, line, kTextRight, line + height), colour);
      line += height;
    }
  };
  row(kTitleLine, 0, kBright, kRowHeights[0]);
  row(kArtistLine, 1, kText, kRowHeights[1]);
  row(kAlbumLine, 2, kText, kRowHeights[2]);
  row(kDetailLine, kSmallest, kDim, kRowHeights[3]);
  row(kLabelLine, kSmallest, kDim, kRowHeights[3]);
  if (!now.playing) {
    static const std::wstring nothing = L"Nothing is playing";
    label(canvas, kNothingPlace, 1, nothing,
          D2D1::RectF(kTextLeft, kCoverTop, kTextRight, kCoverTop + kRowHeights[0]), kDim);
  }

  // Progress: the times and the format, then the bar (the waveform minibar when hosted).
  if (own_bar) {
    plain_bar(canvas, now, accent);
  }
  times_line(canvas, now);
}

void Painter::plain_bar(ID2D1RenderTarget& canvas, const NowPlaying& now, std::uint32_t accent) {
  fill(canvas, kPlainBar, kTrack);
  if (now.length > 0.0) {
    const auto share = static_cast<float>(std::clamp(now.position / now.length, 0.0, 1.0));
    fill(canvas,
         D2D1::RectF(kPlainBar.left, kPlainBar.top,
                     kPlainBar.left + ((kPlainBar.right - kPlainBar.left) * share), kPlainBar.bottom),
         accent);
  }
}

void Painter::times_line(ID2D1RenderTarget& canvas, const NowPlaying& now) {
  label(canvas, kElapsedPlace, kSmallest, now.elapsed, kTimesArea, kText);
  label(canvas, kTotalPlace, kSmallest, now.total, kTimesArea, kText, DWRITE_TEXT_ALIGNMENT_TRAILING);
  label(canvas, kAudioLine, kSmallest, now.lines.at(kAudioLine), kTimesArea, kDim,
        DWRITE_TEXT_ALIGNMENT_CENTER);
}

int Painter::bar_pixels(const NowPlaying& now, float scale) noexcept {
  if (now.length <= 0.0) {
    return 0;
  }
  const double share = std::clamp(now.position / now.length, 0.0, 1.0);
  return static_cast<int>(share * static_cast<double>((kPlainBar.right - kPlainBar.left) * scale));
}

void Painter::paint_part(ID2D1RenderTarget& canvas, float scale, Part part, const NowPlaying& now,
                         const std::function<void(D2D1_RECT_F)>& visualiser) {
  if (part == Part::Band) {
    return;  // (layout C's)
  }
  D2D1_RECT_F place = kVisualiserArea;
  std::uint32_t under = kBackground;
  if (part == Part::Times) {
    place = kTimesArea;
    under = kPanel;
  } else if (part == Part::Bar) {
    place = kPlainBar;
    under = kPanel;
  }
  // Widened to whole pixels: inside, everything is drawn again from the ground up (edges
  // blended as a whole paint blends them); outside, nothing is touched.
  const auto out = [scale](float units) { return std::floor(units * scale) / scale; };
  const auto in = [scale](float units) { return std::ceil(units * scale) / scale; };
  const D2D1_RECT_F whole = D2D1::RectF(out(place.left), out(place.top), in(place.right), in(place.bottom));
  canvas.PushAxisAlignedClip(whole, D2D1_ANTIALIAS_MODE_ALIASED);
  ground(canvas, whole, under);
  switch (part) {
    case Part::Visualiser:
      visualiser(kVisualiserArea);
      break;
    case Part::Times:
      times_line(canvas, now);
      break;
    case Part::Bar:
      plain_bar(canvas, now, as_rgb(layout_accent()));
      break;
    case Part::Band:
      break;
  }
  canvas.PopAxisAlignedClip();
}

}  // namespace foc::layout
