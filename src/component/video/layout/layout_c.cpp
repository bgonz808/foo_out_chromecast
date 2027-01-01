#include "layout_c.h"

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <d2d1effects_2.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "component/video/layout_colours.h"
#include "component/video/video_board.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/contrast.h"
#include "core/video/layout/litany.h"
#include "core/video/layout/scrim_shape.h"
#include "core/video/layout/text_look.h"

namespace foc::layout {
namespace {

using Microsoft::WRL::ComPtr;
using video::layout::Box;
using video::layout::Line;

// Whether two boxes share any of their insides (an empty one shares none).
bool meets(const Box& one, const Box& other) noexcept {
  return !one.empty() && !other.empty() && one.left < other.right && other.left < one.right &&
         one.top < other.bottom && other.top < one.bottom;
}

constexpr std::uint32_t kBackground = 0x0E0F13;
constexpr std::uint32_t kPanel = 0x16181F;  // the band, with no cover to make its backdrop of
constexpr std::uint32_t kTimes = 0xD6DAE2;
constexpr std::uint32_t kTrack = 0x2A2E39;
constexpr std::uint32_t kScrim = 0x08080C;
constexpr float kScrimPad = 12.0F;
constexpr float kScrimRadius = 8.0F;
constexpr float kBarRadius = 4.0F;
// A badge at its usual size: its pill's height, the spaces round it (LayoutC::BadgeSize).
constexpr float kBadgeHeight = 36.0F;
constexpr float kBadgePad = 12.0F;
constexpr float kBadgeGap = 10.0F;
constexpr float kBadgeAbove = 14.0F;
constexpr float kCapsShare = 0.7F;              // Segoe UI's capitals, of its size (if the font says nothing)
constexpr float kScrimEnds = kScrimPad / 2.0F;  // the badges' scrim, past each end
constexpr float kSameRoom = 0.5F;               // a label laid out in a width this near is not laid out again
// A title too wide for its column: smaller down to this share of its size, then on two lines at it.
constexpr float kTitleLeast = 0.68F;
constexpr float kTitleStep = 1.0F;
constexpr int kTitleTries = 4;
constexpr float kTitleLines = 2.0F;
constexpr float kNoLimit = 100000.0F;  // a width to measure a line's own in
// A cover out of the band is kept on the card this long (the band worker hands it again only
// after half that: band_worker.cpp).
constexpr std::chrono::seconds kKeptOutOfBand{60};
// The lines' rows at their usual sizes, by Line.
constexpr std::array<float, video::layout::kTextLines> kHeights{66.0F, 48.0F, 44.0F, 32.0F, 32.0F};
// IDWriteFactory's identifier. Its header offers it only through a compiler extension.
constexpr GUID kTextFactoryId = {
    0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};

D2D1_RECT_F rect(const Box& box) noexcept {
  return D2D1::RectF(box.left, box.top, box.right, box.bottom);
}

Box overlap(const Box& one, const Box& other) noexcept {
  return Box{.left = std::max(one.left, other.left),
             .top = std::max(one.top, other.top),
             .right = std::min(one.right, other.right),
             .bottom = std::min(one.bottom, other.bottom)};
}

constexpr std::size_t index_of(Line line) noexcept {
  return static_cast<std::size_t>(line);
}

// The height of `format`'s capitals, from its font's metrics.
float caps_of(IDWriteFactory& factory, IDWriteTextFormat& format) {
  const float guess = format.GetFontSize() * kCapsShare;
  std::wstring name(static_cast<std::size_t>(format.GetFontFamilyNameLength()) + 1, L'\0');
  ComPtr<IDWriteFontCollection> fonts;
  UINT32 index = 0;
  BOOL exists = FALSE;
  ComPtr<IDWriteFontFamily> family;
  ComPtr<IDWriteFont> font;
  if (format.GetFontFamilyName(name.data(), static_cast<UINT32>(name.size())) < 0 ||
      factory.GetSystemFontCollection(&fonts) < 0 ||
      fonts->FindFamilyName(name.data(), &index, &exists) < 0 || exists == FALSE ||
      fonts->GetFontFamily(index, &family) < 0 ||
      family->GetFirstMatchingFont(format.GetFontWeight(), format.GetFontStretch(), format.GetFontStyle(),
                                   &font) < 0) {
    return guess;
  }
  DWRITE_FONT_METRICS metrics{};
  font->GetMetrics(&metrics);
  return metrics.designUnitsPerEm == 0 ? guess
                                       : format.GetFontSize() * static_cast<float>(metrics.capHeight) /
                                             static_cast<float>(metrics.designUnitsPerEm);
}

TextLayer::Look look_of(const LayoutChoice& choice) noexcept {
  return TextLayer::Look{
      .colour = choice.colour, .edge = choice.edge, .frost = choice.frost, .contrast = choice.contrast};
}

// How much of what lies under them the layout's grounds cover: all of it, or - laid over the
// visualizer - the share chosen.
float ground_share_of(const LayoutChoice& choice) noexcept {
  constexpr float kPercent = 100.0F;
  return choice.visual_whole() ? static_cast<float>(choice.ground) / kPercent : 1.0F;
}

}  // namespace

LayoutC::LayoutC(const LayoutChoice& choice, std::unique_ptr<CoverStyle> style)
    : style_(std::move(style)),
      family_(choice.family_name().empty() ? video::layout::kPluginFont : choice.family_name()),
      sizes_(choice.text_sizes),
      geometry_(video::layout::band_geometry(choice.shape())),
      backdrop_crop_(video::layout::fill_crop(geometry_.ground, 1.0F, 1.0F)),
      cover_crop_(video::layout::fill_crop(geometry_.cover, 1.0F, 1.0F)),
      layers_{TextLayer(look_of(choice)), TextLayer(look_of(choice))},
      contrast_(choice.contrast),
      times_edge_(choice.edge),
      times_black_(choice.colour == video::layout::TextColour::Black),
      accent_from_(choice.accent),
      fill_(choice.place == video::layout::CoverPlace::Fill),
      over_(choice.text_on_cover()),
      panel_(choice.frost == video::layout::Frost::Panel),
      tight_bar_(choice.bar_fit == video::layout::BarFit::Tight),
      drop_wave_(choice.bar_ground == video::layout::BarGround::Drop),
      over_visual_(choice.visual_whole()),
      ground_share_(ground_share_of(choice)),
      shadows_(choice.cases_look.shadow_scale == 0
                   ? video::layout::ShadowScale::from(style_->finest_shadow_scale())
                   : video::layout::ShadowScale::fixed_at(choice.cases_look.shadow_scale)) {
  style_->set_clock(&clock_);
  style_->set_shadow_scale(shadows_.scale());
  style_->set_ground_share(ground_share_);
  shadow_state_.scale = shadows_.scale();
  shadow_state_.fixed = shadows_.fixed();
}

bool LayoutC::retune(ID2D1DeviceContext& target, const LayoutChoice& choice, float scale) {
  const std::wstring family(choice.family_name().empty() ? video::layout::kPluginFont : choice.family_name());
  const bool text = family != family_ || !(choice.text_sizes == sizes_);
  family_ = family;
  sizes_ = choice.text_sizes;
  geometry_ = video::layout::band_geometry(choice.shape());
  backdrop_crop_ = video::layout::fill_crop(geometry_.ground, 1.0F, 1.0F);
  cover_crop_ = video::layout::fill_crop(geometry_.cover, static_cast<float>(cover_size_.width),
                                         static_cast<float>(cover_size_.height));
  layers_ = {TextLayer(look_of(choice)), TextLayer(look_of(choice))};
  contrast_ = choice.contrast;
  times_edge_ = choice.edge;
  times_black_ = choice.colour == video::layout::TextColour::Black;
  accent_from_ = choice.accent;
  fill_ = choice.place == video::layout::CoverPlace::Fill;
  over_ = choice.text_on_cover();
  panel_ = choice.frost == video::layout::Frost::Panel;
  tight_bar_ = choice.bar_fit == video::layout::BarFit::Tight;
  drop_wave_ = choice.bar_ground == video::layout::BarGround::Drop;
  over_visual_ = choice.visual_whole();
  ground_share_ = ground_share_of(choice);
  style_->set_ground_share(ground_share_);
  // The shadows' scale: the setting's if it changed (a scale found as the band drew is kept).
  const std::uint32_t shadow = choice.cases_look.shadow_scale;
  if (shadow == 0 ? shadows_.fixed() : (!shadows_.fixed() || shadows_.scale() != shadow)) {
    shadows_ = shadow == 0 ? video::layout::ShadowScale::from(style_->finest_shadow_scale())
                           : video::layout::ShadowScale::fixed_at(shadow);
    style_->set_shadow_scale(shadows_.scale());
    shadow_state_.scale = shadows_.scale();
    shadow_state_.fixed = shadows_.fixed();
  }
  // The band as many slots as it has now (the next plan fills them); what was laid out or kept for
  // the old places, let go.
  history_count_ = std::min(history_count_, geometry_.slots);
  next_count_ = std::min(next_count_, geometry_.slots);
  labels_ = {};
  scrims_ = {};
  fits_.fill(1.0F);
  for (KeptText& kept : kept_text_) {
    kept.valid = false;
  }
  stretched_.Reset();
  stretched_from_ = nullptr;
  relit_.reset();
  find_ = true;
  style_->retune(target, choice.cases_look, geometry_, scale, fill_,
                 CoverLay{.fill_edge = choice.fill_edge,
                          .overlap = choice.overlap,
                          .scatter = choice.scatter,
                          .askew = choice.askew,
                          .perspective = choice.perspective});
  if (text) {
    // Another font or sizes: the formats made again.
    for (auto& format : formats_) {
      format.Reset();
    }
    text_factory_.Reset();
    return prepare_text();
  }
  return true;
}

bool LayoutC::prepare_text() {
  if (text_factory_ != nullptr) {
    return true;
  }
  ComPtr<IUnknown> made;
  if (DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, kTextFactoryId, &made) < 0 ||
      made.As(&text_factory_) < 0) {
    return false;
  }
  constexpr std::array<DWRITE_FONT_WEIGHT, kFormats> kWeights{
      DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_WEIGHT_NORMAL,
      DWRITE_FONT_WEIGHT_NORMAL,    DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_WEIGHT_SEMI_BOLD,
      DWRITE_FONT_WEIGHT_NORMAL};
  for (std::size_t index = 0; index < formats_.size(); ++index) {
    // (A family the system lacks: DirectWrite's own fallback draws the text.)
    if (text_factory_->CreateTextFormat(family_.c_str(), nullptr, kWeights.at(index),
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                        sizes_.of(static_cast<video::layout::TextElement>(index)), L"",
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
  badge_caps_ = caps_of(*text_factory_.Get(), *formats_.at(static_cast<std::size_t>(Format::Badge)).Get());
  times_caps_ = caps_of(*text_factory_.Get(), *formats_.at(static_cast<std::size_t>(Format::Times)).Get());
  return true;
}

void LayoutC::forget_target() {
  brush_.Reset();
  backdrop_.Reset();
  stretched_.Reset();
  for (TextLayer& layer : layers_) {
    layer.forget_target();
  }
  times_text_.forget_target();
  style_->forget_target();
  clock_.forget();
  for (KeptText& kept : kept_text_) {
    kept = KeptText{};
  }
  chroma_.Reset();
  wave_ = nullptr;  // (the composer's: set again)
}

D2D1_RECT_F LayoutC::visualiser_area() const noexcept {
  return rect(geometry_.visualiser);
}

std::uint32_t LayoutC::accent() const noexcept {
  return accent_from_ == video::layout::AccentFrom::Art && art_accent_.known ? art_accent_.rgb
                                                                             : as_rgb(layout_accent());
}

void LayoutC::set_cover(ID2D1DeviceContext& target, const CoverPixels& cover) {
  constexpr UINT kBytesPerPixel = 4;
  style_->set_current(target, cover);
  for (KeptText& kept : kept_text_) {
    kept.valid = false;  // (its ground changes)
  }
  // (New text is drawn over the cover before until its own arrives: Auto's color is not held to a
  // choice made over that one. The covers beside that follow keep it, unless the other is clearly
  // better: near ties would flip it back and forth as they land.)
  for (TextLayer& layer : layers_) {
    layer.choose_afresh();
  }
  backdrop_.Reset();
  stretched_.Reset();
  backdrop_bright_ = {};
  cover_bright_ = {};
  style_->set_surround(cover.ground != nullptr
                           ? video::layout::surround_of(cover.ground->backdrop, backdrop_crop_)
                           : video::layout::Surround{});
  art_accent_ = cover.ground != nullptr ? cover.ground->accent : video::layout::ArtAccent{};
  cover_size_ = D2D1::SizeU(cover.width, cover.height);
  cover_crop_ = video::layout::fill_crop(geometry_.cover, static_cast<float>(cover.width),
                                         static_cast<float>(cover.height));
  if (cover.ground == nullptr || !cover.ground->backdrop.known) {
    return;
  }
  const video::layout::Backdrop& made = cover.ground->backdrop;
  constexpr UINT kSide = video::layout::Backdrop::kSide;
  (void)target.CreateBitmap(
      D2D1::SizeU(kSide, kSide), made.pixels.data(), kSide * kBytesPerPixel,
      D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
      &backdrop_);
  backdrop_bright_ = made.bright;
  cover_bright_ = cover.ground->bright;
}

void LayoutC::set_litany(const video::layout::Litany& litany) {
  if (litany.lines != litany_.lines) {  // (a badge may change within a track: the bitrate)
    for (TextLayer& layer : layers_) {
      layer.choose_afresh();
    }
    fits_.fill(1.0F);
  }
  if (litany != litany_) {
    for (KeptText& kept : kept_text_) {
      kept.valid = false;
    }
  }
  litany_ = litany;
}

void LayoutC::set_band(ID2D1DeviceContext& target, const BandPlan& plan) {
  const auto take = [this, &target](std::span<const SlotCover> slots, std::span<std::uint64_t> keys) {
    for (std::size_t at = 0; at < slots.size(); ++at) {
      keys[at] = slots[at].key;
      if (slots[at].pixels != nullptr) {
        style_->keep(target, slots[at].key, *slots[at].pixels, slots[at].text);
      }
    }
  };
  if (plan.current != nullptr) {
    style_->set_current_text(target, *plan.current);
  }
  for (KeptText& kept : kept_text_) {
    kept.valid = false;  // (the cases under it may change)
  }
  history_count_ = std::min(plan.history_count, geometry_.slots);
  next_count_ = std::min(plan.next_count, geometry_.slots);
  take(std::span(plan.history).first(history_count_), history_);
  take(std::span(plan.next).first(next_count_), next_);
}

void LayoutC::let_go_unused(Clock::time_point now) noexcept {
  style_->let_go_unused(now - kKeptOutOfBand);
}

bool LayoutC::brush(ID2D1DeviceContext& canvas) {
  return brush_ != nullptr || canvas.CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush_) >= 0;
}

void LayoutC::fill(ID2D1DeviceContext& canvas, const D2D1_RECT_F& area, std::uint32_t colour, float alpha) {
  brush_->SetColor(D2D1::ColorF(colour, alpha));
  canvas.FillRectangle(area, brush_.Get());
}

LayoutC::Label* LayoutC::laid_out(std::size_t place, Format format, const std::wstring& text, float room,
                                  float height, DWRITE_TEXT_ALIGNMENT alignment, float fit) {
  if (text.empty() || text_factory_ == nullptr) {
    return nullptr;
  }
  constexpr float kSameFit = 0.001F;
  Label& kept = labels_.at(place);
  if (kept.layout == nullptr || kept.text != text || std::fabs(kept.room - room) > kSameRoom ||
      kept.alignment != alignment || std::fabs(kept.fit - fit) > kSameFit) {
    kept.layout.Reset();
    IDWriteTextFormat& chosen = *formats_.at(static_cast<std::size_t>(format)).Get();
    if (text_factory_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), &chosen,
                                        std::max(room, 1.0F), height, &kept.layout) < 0) {
      return nullptr;
    }
    kept.layout->SetTextAlignment(alignment);
    kept.text = text;
    const float size = chosen.GetFontSize() * fit;
    if (std::fabs(fit - 1.0F) > kSameFit) {
      (void)kept.layout->SetFontSize(
          size, DWRITE_TEXT_RANGE{.startPosition = 0, .length = static_cast<UINT32>(text.size())});
    }
    if (format == Format::Title) {
      fit_title(kept, std::max(room, 1.0F), height, size);
    }
    DWRITE_TEXT_METRICS metrics{};
    if (kept.layout->GetMetrics(&metrics) >= 0) {
      kept.offset = metrics.left;
      kept.width = metrics.width;
      kept.height = metrics.height;
      // (A font whose lines are taller than the row: the layout as tall as they are, not cut.)
      if (metrics.height > kept.layout->GetMaxHeight()) {
        (void)kept.layout->SetMaxHeight(metrics.height);
      }
    }
    DWRITE_LINE_METRICS line{};
    UINT32 lines = 0;
    kept.baseline = kept.layout->GetLineMetrics(&line, 1, &lines) >= 0 ? line.baseline : 0.0F;
    // (How far the letters reach past the layout's box each way; less than 0: short of it.)
    DWRITE_OVERHANG_METRICS over{};
    kept.ink =
        kept.layout->GetOverhangMetrics(&over) >= 0
            ? Box{.left = -over.left,
                  .top = -over.top,
                  .right = kept.layout->GetMaxWidth() + over.right,
                  .bottom = kept.layout->GetMaxHeight() + over.bottom}
            : Box{.left = kept.offset, .top = 0.0F, .right = kept.offset + kept.width, .bottom = kept.height};
    kept.room = room;
    kept.alignment = alignment;
    kept.fit = fit;
  }
  return &kept;
}

void LayoutC::fit_title(Label& label, float room, float height, float size) {
  IDWriteTextLayout& layout = *label.layout.Get();
  // Its own width: measured without the room's limit (the ellipsis would cut it).
  const auto own_width = [&layout, room] {
    DWRITE_TEXT_METRICS metrics{};
    layout.SetMaxWidth(kNoLimit);
    const float width = layout.GetMetrics(&metrics) >= 0 ? metrics.widthIncludingTrailingWhitespace : 0.0F;
    layout.SetMaxWidth(room);
    return width;
  };
  float width = own_width();
  if (width <= room) {
    return;
  }
  const DWRITE_TEXT_RANGE all{.startPosition = 0, .length = static_cast<UINT32>(label.text.size())};
  // Smaller, as far as it needs (text scales nearly as its size: a step or two more at most).
  const float least = std::floor(size * kTitleLeast);
  float smaller = std::max(least, std::floor(size * room / width));
  for (int tries = 0; tries < kTitleTries; ++tries) {
    layout.SetFontSize(smaller, all);
    width = own_width();
    if (width <= room || smaller <= least) {
      break;
    }
    smaller = std::max(least, smaller - kTitleStep);
  }
  layout.SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  if (width <= room) {
    return;
  }
  // Still too wide at the least size: two lines (an ellipsis where even they fall short).
  DWRITE_LINE_METRICS line{};
  UINT32 lines = 0;
  (void)layout.GetLineMetrics(&line, 1, &lines);
  layout.SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
  layout.SetMaxHeight(std::max(height, line.height * kTitleLines));
}

std::uint32_t LayoutC::ground_under(const Box& box) const noexcept {
  std::uint32_t ground = kPanel;
  if (backdrop_bright_.known) {
    ground = video::layout::brightest_in(backdrop_bright_,
                                         video::layout::share_of(box, geometry_.ground, backdrop_crop_));
  }
  if (over_ && cover_bright_.known) {
    const Box on_cover = overlap(box, geometry_.cover);
    if (!on_cover.empty()) {
      ground = video::layout::brighter(
          ground, video::layout::brightest_in(
                      cover_bright_, video::layout::share_of(on_cover, geometry_.cover, cover_crop_)));
    }
  }
  if (ground_share_ < 1.0F) {
    // The visualizer shows through the ground, and may be white there: as bright as that would be.
    constexpr std::uint32_t kChannel = 0xFFU;
    constexpr std::uint32_t kBits = 8;
    std::uint32_t seen = 0;
    for (std::uint32_t shift = 0; shift < 3 * kBits; shift += kBits) {
      const auto level = static_cast<float>((ground >> shift) & kChannel);
      const float through = level + ((static_cast<float>(kChannel) - level) * (1.0F - ground_share_));
      seen |= static_cast<std::uint32_t>(std::lround(through)) << shift;
    }
    ground = seen;
  }
  return ground;
}

void LayoutC::lowest(ID2D1DeviceContext& canvas, const D2D1_RECT_F& area) {
  if (!over_visual_) {
    fill(canvas, area, kBackground);
    return;
  }
  canvas.PushAxisAlignedClip(area, D2D1_ANTIALIAS_MODE_ALIASED);
  canvas.Clear(D2D1::ColorF(0, 0.0F));
  canvas.PopAxisAlignedClip();
}

void LayoutC::backdrop(ID2D1DeviceContext& canvas) {
  const D2D1_RECT_F place = rect(geometry_.ground);
  if (over_visual_) {
    lowest(canvas, place);  // (what was there would show through a ground that covers only a share)
    if (ground_share_ <= 0.0F) {
      return;
    }
  }
  if (backdrop_ == nullptr) {
    fill(canvas, place, kPanel, ground_share_);
    return;
  }
  if (ID2D1Bitmap1* wash = stretched(canvas); wash != nullptr) {
    canvas.DrawBitmap(wash, &place, ground_share_, D2D1_INTERPOLATION_MODE_LINEAR, nullptr, nullptr);
    return;
  }
  const D2D1_SIZE_F size = backdrop_->GetSize();
  const D2D1_RECT_F source =
      D2D1::RectF(backdrop_crop_.left * size.width, backdrop_crop_.top * size.height,
                  backdrop_crop_.right * size.width, backdrop_crop_.bottom * size.height);
  canvas.DrawBitmap(backdrop_.Get(), &place, ground_share_, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC,
                    &source, nullptr);
}

// The backdrop's few dozen pixels stretched over the whole band, smoothly (cubic), cost the card
// more than anything else in a moving band: 2.4 of a 2160p picture's 4.6 ms (Intel's, 2026-12-18).
// Stretched once to a quarter of the band's pixels each way, then that drawn stretched the rest of
// the way (linear) for every picture: the same to the eye (a wash this smooth differs by under a
// tenth of a level), and a texture read a pixel.
ID2D1Bitmap1* LayoutC::stretched(ID2D1DeviceContext& canvas) {
  static constexpr float kShare = 4.0F;    // the band's pixels to one of the stretched backdrop's, each way
  static constexpr float kMost = 4096.0F;  // (a bitmap's side, at most)
  const Box& ground = geometry_.ground;
  const auto pixels = [this](float units) {
    return static_cast<UINT32>(std::clamp(std::ceil(units * scale_ / kShare), 1.0F, kMost));
  };
  const D2D1_SIZE_U size = D2D1::SizeU(pixels(ground.width()), pixels(ground.height()));
  if (stretched_ != nullptr && stretched_from_ == backdrop_.Get() && stretched_size_.width == size.width &&
      stretched_size_.height == size.height) {
    return stretched_.Get();
  }
  stretched_.Reset();
  // (Drawn on a context of its own: this one may be mid-paint, clipped.)
  ComPtr<ID2D1Device> device;
  canvas.GetDevice(device.GetAddressOf());
  ComPtr<ID2D1DeviceContext> side;
  ComPtr<ID2D1Bitmap1> made;
  if (device == nullptr || device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &side) < 0 ||
      side->CreateBitmap(size, nullptr, 0,
                         D2D1::BitmapProperties1(
                             D2D1_BITMAP_OPTIONS_TARGET,
                             D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                         &made) < 0) {
    return nullptr;
  }
  const D2D1_SIZE_F from = backdrop_->GetSize();
  const D2D1_RECT_F source =
      D2D1::RectF(backdrop_crop_.left * from.width, backdrop_crop_.top * from.height,
                  backdrop_crop_.right * from.width, backdrop_crop_.bottom * from.height);
  const D2D1_RECT_F place =
      D2D1::RectF(0.0F, 0.0F, static_cast<float>(size.width), static_cast<float>(size.height));
  side->SetTarget(made.Get());
  side->BeginDraw();
  side->DrawBitmap(backdrop_.Get(), &place, 1.0F, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, &source,
                   nullptr);
  if (side->EndDraw() < 0) {
    return nullptr;
  }
  stretched_ = std::move(made);
  stretched_size_ = size;
  stretched_from_ = backdrop_.Get();
  return stretched_.Get();
}

void LayoutC::bar(ID2D1DeviceContext& canvas, const NowPlaying& now) {
  if (wave_ != nullptr) {
    wave(canvas);
    return;
  }
  const Box& place = geometry_.bar;
  const float radius = tight_bar_ ? 0.0F : kBarRadius;
  brush_->SetColor(D2D1::ColorF(kTrack));
  canvas.FillRoundedRectangle(D2D1::RoundedRect(rect(place), radius, radius), brush_.Get());
  if (now.length > 0.0) {
    const auto share = static_cast<float>(std::clamp(now.position / now.length, 0.0, 1.0));
    brush_->SetColor(D2D1::ColorF(accent_));
    canvas.FillRoundedRectangle(
        D2D1::RoundedRect(
            D2D1::RectF(place.left, place.top, place.left + (place.width() * share), place.bottom), radius,
            radius),
        brush_.Get());
  }
}

// The waveform's picture in the bar's place, pixel for pixel; its background left out if asked (a chroma
// key on the card: the band's backdrop, drawn first, shows through).
void LayoutC::wave(ID2D1DeviceContext& canvas) {
  const D2D1_RECT_F place = rect(geometry_.bar);
  if (!drop_wave_ || !wave_key_ ||
      (chroma_ == nullptr && canvas.CreateEffect(CLSID_D2D1ChromaKey, &chroma_) < 0)) {
    canvas.DrawBitmap(wave_, place, 1.0F, D2D1_INTERPOLATION_MODE_LINEAR, nullptr);
    return;
  }
  constexpr float kTolerance = 0.12F;
  constexpr float kChannel = 255.0F;
  constexpr unsigned kRed = 16U;
  constexpr unsigned kGreen = 8U;
  constexpr std::uint32_t kByte = 0xFFU;
  const std::uint32_t key = *wave_key_;
  chroma_->SetInput(0, wave_);
  (void)chroma_->SetValue(D2D1_CHROMAKEY_PROP_COLOR,
                          D2D1::Vector3F(static_cast<float>((key >> kRed) & kByte) / kChannel,
                                         static_cast<float>((key >> kGreen) & kByte) / kChannel,
                                         static_cast<float>(key & kByte) / kChannel));
  (void)chroma_->SetValue(D2D1_CHROMAKEY_PROP_TOLERANCE, kTolerance);
  (void)chroma_->SetValue(D2D1_CHROMAKEY_PROP_FEATHER, TRUE);
  D2D1_MATRIX_3X2_F kept{};
  canvas.GetTransform(&kept);
  canvas.SetTransform(
      D2D1::Matrix3x2F::Translation(std::round(place.left * scale_), std::round(place.top * scale_)));
  canvas.DrawImage(chroma_.Get());
  canvas.SetTransform(kept);
}

void LayoutC::times(ID2D1DeviceContext& canvas, const NowPlaying& now) {
  const Box& place = geometry_.times;
  // (The digits in the box's middle: the baseline half their height under it.)
  const float baseline = place.top + ((place.height() + times_caps_) / 2.0F);
  std::array<EdgedText::Text, EdgedText::kMostTexts> texts{};
  std::size_t count = 0;
  const auto add = [&](std::size_t at, const std::wstring& text, DWRITE_TEXT_ALIGNMENT alignment) {
    if (const Label* label = laid_out(at, Format::Times, text, place.width(), place.height(), alignment);
        label != nullptr) {
      texts.at(count++) = EdgedText::Text{.layout = label->layout.Get(),
                                          .origin = D2D1::Point2F(place.left, baseline - label->baseline),
                                          .key = std::hash<std::wstring>{}(text)};
    }
  };
  add(kElapsedPlace, now.elapsed, DWRITE_TEXT_ALIGNMENT_LEADING);
  add(kTotalPlace, now.total, DWRITE_TEXT_ALIGNMENT_TRAILING);
  const std::span<const EdgedText::Text> shown = std::span(texts).first(count);
  if (geometry_.times_on != video::layout::TimesOn::Strip || over_visual_) {
    // Tight: over the band's backdrop (or with no strip under them: over the visualizer), the letters
    // edged as the band's text is.
    const video::layout::TextColours& colours =
        times_black_ ? video::layout::kBlackText : video::layout::kWhiteText;
    times_text_.paint(canvas, scale_, shown, times_edge_, times_black_ ? colours.badge : kTimes, colours.edge,
                      *brush_.Get());
    return;
  }
  brush_->SetColor(D2D1::ColorF(kTimes));
  for (const EdgedText::Text& text : shown) {
    canvas.DrawTextLayout(text.origin, text.layout, brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
  }
}

float LayoutC::row_height(std::size_t line, float fit) const noexcept {
  return kHeights.at(line) * sizes_.share(static_cast<video::layout::TextElement>(line)) * fit;
}

LayoutC::BadgeSize LayoutC::badge_size(float fit) const noexcept {
  const float share = sizes_.share(video::layout::TextElement::Badges) * fit;
  return BadgeSize{.height = kBadgeHeight * share,
                   .pad = kBadgePad * share,
                   .gap = kBadgeGap * share,
                   .above = kBadgeAbove * share};
}

float LayoutC::scrim_needed(std::uint32_t colour, const Box& box, bool large) const noexcept {
  return video::layout::scrim_alpha(colour, ground_under(box), kScrim,
                                    video::layout::contrast_aim(contrast_, large));
}

TextLayer::Part LayoutC::part_of(const Label& label, float left, float top, std::size_t line) noexcept {
  return TextLayer::Part{.layout = label.layout.Get(),
                         .origin = D2D1::Point2F(left, top),
                         .card = Box{.left = left + label.ink.left - video::layout::kCardPadAcross,
                                     .top = top + label.ink.top - video::layout::kCardPadDown,
                                     .right = left + label.ink.right + video::layout::kCardPadAcross,
                                     .bottom = top + label.ink.bottom + video::layout::kCardPadDown},
                         .line = static_cast<std::uint8_t>(line)};
}

void LayoutC::nothing(ID2D1DeviceContext& canvas) {
  static const std::wstring words = L"Nothing is playing";
  const Box& area = geometry_.text;
  constexpr std::size_t kArtist = index_of(Line::Artist);
  const float height = row_height(kArtist, 1.0F);
  const Label* label =
      laid_out(kNothingPlace, Format::Artist, words, area.width(), height, DWRITE_TEXT_ALIGNMENT_LEADING);
  if (label == nullptr) {
    return;
  }
  const float top = area.top + ((area.height() - height) / 2.0F);
  if (panel_) {
    const float text_left = area.left + label->offset;
    const Box panel{.left = text_left - kScrimPad,
                    .top = top,
                    .right = text_left + label->width + kScrimPad,
                    .bottom = top + height};
    const float alpha = scrim_needed(video::layout::kWhiteText.lines.at(kArtist), panel, false);
    if (alpha > 0.0F) {
      brush_->SetColor(D2D1::ColorF(kScrim, alpha));
      canvas.FillRoundedRectangle(D2D1::RoundedRect(rect(panel), kScrimRadius, kScrimRadius), brush_.Get());
    }
  }
  const std::array<TextLayer::Part, 1> part{part_of(*label, area.left, top, kArtist)};
  layers_.at(0).paint(canvas, scale_, part, accent_, find_, *brush_.Get());
}

LayoutC::Badges LayoutC::measure_badges(float room, float fit) {
  // As many badges as the column has room for, in order; the rest are left out.
  const BadgeSize size = badge_size(fit);
  Badges made;
  for (std::size_t at = 0; at < made.labels.size(); ++at) {
    const Label* badge = laid_out(kBadgePlace + at, Format::Badge, litany_.badges.at(at), room, size.height,
                                  DWRITE_TEXT_ALIGNMENT_LEADING, fit);
    const float wider =
        badge == nullptr ? 0.0F : (made.width > 0.0F ? size.gap : 0.0F) + badge->width + (2.0F * size.pad);
    if (badge != nullptr && made.width + wider <= room) {
      made.labels.at(at) = badge;
      made.width += wider;
    }
  }
  return made;
}

void LayoutC::fill_scrim(ID2D1DeviceContext& canvas, Scrim& scrim, std::span<const Box> boxes, float alpha) {
  const auto same = [](const Box& one, const Box& other) {
    constexpr float kSame = 0.01F;
    return std::fabs(one.left - other.left) < kSame && std::fabs(one.top - other.top) < kSame &&
           std::fabs(one.right - other.right) < kSame && std::fabs(one.bottom - other.bottom) < kSame;
  };
  const std::size_t count = std::min(boxes.size(), scrim.boxes.size());
  const bool kept = scrim.shape != nullptr && scrim.count == count &&
                    std::ranges::equal(boxes.first(count), std::span(scrim.boxes).first(count), same);
  if (!kept && !outline(canvas, scrim, boxes.first(count))) {
    return;
  }
  if (alpha > 0.0F) {
    brush_->SetColor(D2D1::ColorF(kScrim, alpha));
    canvas.FillGeometry(scrim.shape.Get(), brush_.Get());
  }
}

// The scrim's outline: its corners rounded both ways, as arcs between the sides (made once per
// change of its boxes).
bool LayoutC::outline(ID2D1DeviceContext& canvas, Scrim& scrim, std::span<const Box> boxes) {
  scrim.shape.Reset();
  scrim.count = boxes.size();
  std::ranges::copy(boxes, scrim.boxes.begin());
  std::array<video::layout::ScrimCorner, video::layout::kMostScrimCorners> corners{};
  const std::size_t made = video::layout::scrim_outline(boxes, kScrimRadius, corners);
  constexpr std::size_t kLeastCorners = 3;
  Microsoft::WRL::ComPtr<ID2D1Factory> factory;
  canvas.GetFactory(&factory);
  Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
  if (made < kLeastCorners || factory->CreatePathGeometry(&scrim.shape) < 0 || scrim.shape->Open(&sink) < 0) {
    scrim.shape.Reset();
    return false;
  }
  const auto toward = [](const video::layout::ScrimCorner& from, const video::layout::ScrimCorner& to,
                         float reach) {
    constexpr float kShortest = 1e-3F;
    const float across = to.x - from.x;
    const float down = to.y - from.y;
    const float length = std::max(std::hypot(across, down), kShortest);
    return D2D1::Point2F(from.x + (across * reach / length), from.y + (down * reach / length));
  };
  for (std::size_t at = 0; at <= made; ++at) {
    const video::layout::ScrimCorner& here = corners.at(at % made);
    const video::layout::ScrimCorner& before = corners.at((at + made - 1) % made);
    const video::layout::ScrimCorner& after = corners.at((at + 1) % made);
    const D2D1_POINT_2F exit = toward(here, after, here.radius);
    if (at == 0) {
      sink->BeginFigure(exit, D2D1_FIGURE_BEGIN_FILLED);
      continue;
    }
    sink->AddLine(toward(here, before, here.radius));
    sink->AddArc(D2D1::ArcSegment(
        exit, D2D1::SizeF(here.radius, here.radius), 0.0F,
        here.outward ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
        D2D1_ARC_SIZE_SMALL));
  }
  sink->EndFigure(D2D1_FIGURE_END_CLOSED);
  if (sink->Close() < 0) {
    scrim.shape.Reset();
    return false;
  }
  return true;
}

LayoutC::Block LayoutC::measure_block(const Box& area, std::size_t first, std::size_t last, bool badges,
                                      DWRITE_TEXT_ALIGNMENT alignment, float fit) {
  Block block;
  block.fit = fit;
  for (std::size_t at = first; at <= last && at < video::layout::kTextLines; ++at) {
    const std::wstring& words = litany_.lines.at(at);
    // (A line's format is its element's: the same order.)
    const float usual = row_height(at, fit);
    const Label* label =
        words.empty() ? nullptr
                      : laid_out(at, static_cast<Format>(at), words, area.width(), usual, alignment, fit);
    if (label == nullptr) {
      continue;
    }
    // (A title on two lines takes their height, as does a font with taller lines; any other line its
    // own row's.)
    const float height = label->height > usual + 1.0F ? label->height : usual;
    block.rows.at(block.row_count++) = Block::Row{.label = label, .height = height, .line = at};
    block.height += height;
  }
  block.badge = badge_size(fit);
  if (badges && std::ranges::any_of(litany_.badges, [](const std::wstring& one) { return !one.empty(); })) {
    block.badges = measure_badges(area.width(), fit);
  }
  if (block.badges.width > 0.0F) {
    block.height += (block.row_count > 0 ? block.badge.above : 0.0F) + block.badge.height;
  }
  return block;
}

void LayoutC::column(ID2D1DeviceContext& canvas, const Box& area, std::size_t first, std::size_t last,
                     bool badges, bool right, std::size_t which) {
  // The lines laid out first (a long title may take two), then the block centred in the column. Too
  // tall for it (large sizes chosen): all of it smaller, as far as it needs.
  const DWRITE_TEXT_ALIGNMENT alignment =
      right ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING;
  float& fit = fits_.at(which);
  Block block = measure_block(area, first, last, badges, alignment, fit);
  if (block.height > area.height()) {
    fit *= area.height() / block.height;
    block = measure_block(area, first, last, badges, alignment, fit);
  }
  // Each line and badge a part: its letters, its card or pill.
  std::array<TextLayer::Part, video::layout::kMostParts> parts{};
  std::size_t part_count = 0;
  const float block_top = area.top + ((area.height() - block.height) / 2.0F);
  float top = block_top;
  for (const Block::Row& row : std::span(block.rows).first(block.row_count)) {
    parts.at(part_count++) = part_of(*row.label, area.left, top, row.line);
    top += row.height;
  }
  const BadgeSize& badge = block.badge;
  const float badges_top = top + (block.row_count > 0 ? badge.above : 0.0F);
  float place = right ? area.right - block.badges.width : area.left;
  // (Their capitals in the pills' middle: the baseline half their height under it.)
  const float badge_baseline = badges_top + ((badge.height + (badge_caps_ * fit)) / 2.0F);
  for (const Label* label : block.badges.labels) {
    if (label == nullptr) {
      continue;
    }
    const float width = label->width + (2.0F * badge.pad);
    parts.at(part_count++) = TextLayer::Part{
        .layout = label->layout.Get(),
        .origin = D2D1::Point2F(place + badge.pad - label->offset, badge_baseline - label->baseline),
        .card = Box{.left = place,
                    .top = badges_top,
                    .right = place + width,
                    .bottom = badges_top + badge.height},
        .line = video::layout::kBadgePart};
    place += width + badge.gap;
  }
  if (panel_) {
    panel_under(canvas, area, block, block_top, right, which);
  }
  layers_.at(which).paint(canvas, scale_, std::span(parts).first(part_count), accent_, find_, *brush_.Get());
}

void LayoutC::panel_under(ID2D1DeviceContext& canvas, const Box& area, const Block& block, float top,
                          bool right, std::size_t which) {
  // Each part as wide as its text; as dark as the most demanding of them needs against the brightest of
  // what lies under it (its text is white).
  const video::layout::TextColours& white = video::layout::kWhiteText;
  std::array<Box, video::layout::kMostScrimRows> boxes{};
  std::size_t box_count = 0;
  float alpha = 0.0F;
  float row_top = top;
  for (const Block::Row& row : std::span(block.rows).first(block.row_count)) {
    const float text_left = area.left + row.label->offset;
    const Box box{.left = text_left - kScrimPad,
                  .top = row_top,
                  .right = text_left + row.label->width + kScrimPad,
                  .bottom = row_top + row.height};
    boxes.at(box_count++) = box;
    alpha = std::max(alpha, scrim_needed(white.lines.at(row.line), box, row.line == index_of(Line::Title)));
    row_top += row.height;
  }
  if (block.badges.width > 0.0F) {
    const float badges_top = row_top + (block.row_count > 0 ? block.badge.above : 0.0F);
    const float badges_left = right ? area.right - block.badges.width : area.left;
    const Box box{.left = badges_left - kScrimEnds,
                  .top = badges_top,
                  .right = badges_left + block.badges.width + kScrimEnds,
                  .bottom = badges_top + block.badge.height};
    boxes.at(box_count++) = box;
    alpha = std::max(alpha, scrim_needed(white.badge, box, false));
  }
  if (alpha > 0.0F) {
    fill_scrim(canvas, scrims_.at(which), std::span(boxes).first(box_count), alpha);
  }
}

void LayoutC::band(ID2D1DeviceContext& canvas, const NowPlaying& now, bool may_relight) {
  const Clock::time_point began = Clock::now();
  clock_.begin(canvas);
  // (A new picture of the visualizer's alone: the style's kept band lit by it, if it kept one.)
  const std::optional<CoverStyle::Relit> relit =
      may_relight && now.playing ? style_->relight(canvas, geometry_, fill_) : std::nullopt;
  Clock::time_point backed = began;
  if (relit) {
    clock_.tag_relit();
  } else {
    backdrop(canvas);
    clock_.mark(BandClock::Step::Backdrop, &canvas);
    backed = Clock::now();
    style_->draw(canvas, geometry_, fill_, std::span(history_).first(history_count_),
                 std::span(next_).first(next_count_), now.clock);
  }
  // (A style that marks none: all its covers are the cases'. The current filling the middle, flat,
  // after them.)
  clock_.mark(BandClock::Step::Cases, &canvas);
  clock_.mark(BandClock::Step::Fill, &canvas);
  const Clock::time_point covered = Clock::now();
  const auto draw_text = [&] {
    if (!now.playing) {
      for (KeptText& kept : kept_text_) {
        kept.valid = false;
      }
      nothing(canvas);
    } else if (geometry_.split()) {
      text_column(canvas, 0, [&] {
        column(canvas, geometry_.text, index_of(Line::Title), index_of(Line::Album), false, true, 0);
      });
      text_column(canvas, 1, [&] {
        column(canvas, geometry_.text_after, index_of(Line::Numbers), index_of(Line::Label), true, false, 1);
      });
    } else {
      text_column(canvas, 0, [&] {
        column(canvas, geometry_.text, index_of(Line::Title), index_of(Line::Label), true, false, 0);
      });
    }
  };
  if (!relit) {
    draw_text();
  } else {  // (the text again only where the band was: elsewhere it lies as it was drawn)
    for (std::size_t at = 0; at < relit->count; ++at) {
      const Box& part = relit->parts.at(at);
      if (meets(part, geometry_.text) || meets(part, geometry_.text_after)) {
        canvas.PushAxisAlignedClip(D2D1::RectF(part.left, part.top, part.right, part.bottom),
                                   D2D1_ANTIALIAS_MODE_ALIASED);
        draw_text();
        canvas.PopAxisAlignedClip();
      }
    }
  }
  relit_ = relit;
  clock_.mark(BandClock::Step::Text, &canvas);
  clock_.end();
  band_steps_ =
      BandSteps{.backdrop = backed - began, .covers = covered - backed, .text = Clock::now() - covered};
  if (std::optional<BandClock::Sample> sample = clock_.take(); sample) {
    band_sample_ = sample;
    if (!sample->relit) {
      judge_shadows(*sample);  // (a band lit again draws no shadows: it says nothing of theirs)
    }
  }
}

void LayoutC::text_column(ID2D1DeviceContext& canvas, std::size_t which, const std::function<void()>& draw) {
  KeptText& kept = kept_text_.at(which);
  const auto pixels = [](const D2D1_RECT_U& region) {
    return Box{.left = static_cast<float>(region.left),
               .top = static_cast<float>(region.top),
               .right = static_cast<float>(region.right),
               .bottom = static_cast<float>(region.bottom)};
  };
  // (A whole paint draws it: that is where its frost is found.)
  constexpr float kSameScale = 1.0e-4F;
  if (kept.valid && !find_ && kept.accent == accent_ && std::fabs(kept.scale - scale_) < kSameScale &&
      !style_->moving_over(pixels(kept.region))) {
    D2D1::Matrix3x2F transform;
    canvas.GetTransform(&transform);
    canvas.SetTransform(D2D1::Matrix3x2F::Identity());
    // (Opaque, its own pixels exactly. Not DrawImage's source copy: that clears the rest of the clip.)
    const D2D1_RECT_F place =
        D2D1::RectF(static_cast<float>(kept.region.left), static_cast<float>(kept.region.top),
                    static_cast<float>(kept.region.right), static_cast<float>(kept.region.bottom));
    canvas.DrawBitmap(kept.pixels.Get(), &place, 1.0F, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, nullptr,
                      nullptr);
    canvas.SetTransform(transform);
    ++text_reused_;
    return;
  }
  draw();
  kept.valid = false;
  // Kept when what it shows is settled (no finding under way) and nothing that moves reaches under it:
  // then the next band's would be the same pixels.
  const TextLayer& layer = layers_.at(which);
  ComPtr<ID2D1Image> image;
  canvas.GetTarget(&image);
  ComPtr<ID2D1Bitmap1> target;
  if (!style_->moving() || layer.finding_pending() || image == nullptr || image.As(&target) < 0) {
    return;
  }
  D2D1_RECT_U region = layer.reach();
  if (panel_) {  // (its panel too: the scrims past the text)
    const D2D1_SIZE_U size = target->GetPixelSize();
    const auto past = static_cast<std::uint32_t>(std::ceil((kScrimPad + kScrimEnds) * scale_));
    region = D2D1_RECT_U{.left = region.left > past ? region.left - past : 0,
                         .top = region.top > past ? region.top - past : 0,
                         .right = std::min(region.right + past, size.width),
                         .bottom = std::min(region.bottom + past, size.height)};
  }
  if (region.right <= region.left || region.bottom <= region.top || style_->moving_over(pixels(region))) {
    return;
  }
  const D2D1_SIZE_U size = D2D1::SizeU(region.right - region.left, region.bottom - region.top);
  if (kept.pixels == nullptr || kept.pixels->GetPixelSize().width != size.width ||
      kept.pixels->GetPixelSize().height != size.height) {
    kept.pixels.Reset();
    const D2D1_BITMAP_PROPERTIES1 properties =
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, target->GetPixelFormat());
    if (canvas.CreateBitmap(size, nullptr, 0, &properties, &kept.pixels) < 0) {
      return;
    }
  }
  (void)canvas.Flush();
  const D2D1_POINT_2U at = D2D1::Point2U(0, 0);
  if (kept.pixels->CopyFromBitmap(&at, target.Get(), &region) < 0) {
    return;
  }
  kept.region = region;
  kept.accent = accent_;
  kept.scale = scale_;
  kept.valid = true;
}

void LayoutC::judge_shadows(const BandClock::Sample& sample) {
  std::uint32_t band = 0;
  for (const std::uint32_t step : sample.micros) {
    band += step;
  }
  const std::uint32_t shadows = sample.micros.at(static_cast<std::size_t>(BandClock::Step::Shadows));
  const std::optional<video::layout::ShadowScale::Change> change = shadows_.sample(band, shadows, share_us_);
  if (!change) {
    return;
  }
  style_->set_shadow_scale(change->scale);
  shadow_state_.scale = change->scale;
  shadow_state_.change = change;
  shadow_state_.changed = Clock::now();
  constexpr double kMillis = 1000.0;
  const auto ms = [](std::uint32_t micros) { return static_cast<double>(micros) / kMillis; };
  const char* why = "back over";
  switch (change->why) {
    case video::layout::ShadowScale::Why::Over:
      why = "over";
      break;
    case video::layout::ShadowScale::Why::Room:
      why = "room under";
      break;
    case video::layout::ShadowScale::Why::BackDown:
      break;
  }
  VideoBoard::instance().add_event(
      std::format("Band shadows at 1/{} each way: the band's card time {:.2f} ms (shadows {:.2f}), {} its "
                  "{:.2f} ms share",
                  change->scale, ms(change->band_us), ms(change->shadows_us), why, ms(share_us_)));
}

void LayoutC::tell_band(const BandSteps& steps) const {
  constexpr Clock::duration kLong = std::chrono::milliseconds(4);
  if (steps.backdrop + steps.covers + steps.text < kLong) {
    return;
  }
  const auto ms = [](Clock::duration time) {
    return std::chrono::duration<double, std::milli>(time).count();
  };
  const TextLayer::Steps& text = layers_.at(0).steps();
  VideoBoard::instance().add_event(std::format(
      "Band{}, {} lines: backdrop {:.2f}, covers {:.2f}, text {:.2f} ms (copy {:.2f}, record {:.2f}, finding "
      "{:.2f}, taken {:.2f}, frost {:.2f}, edges {:.2f}, letters {:.2f})",
      find_ ? "" : " (part)", std::lround(video::layout::kCanvasHeight * scale_), ms(steps.backdrop),
      ms(steps.covers), ms(steps.text), ms(text.copy), ms(text.record), ms(text.find), ms(text.take),
      ms(text.frost), ms(text.edges), ms(text.letters)));
}

void LayoutC::paint(ID2D1DeviceContext& canvas, const NowPlaying& now,
                    const std::function<void(D2D1_RECT_F)>& visualiser) {
  if (!brush(canvas)) {
    return;
  }
  accent_ = accent();
  D2D1::Matrix3x2F transform;
  canvas.GetTransform(&transform);
  // (How far one unit across lands: the canvas's scale, read without the transform's union.)
  scale_ =
      transform.TransformPoint(D2D1::Point2F(1.0F, 0.0F)).x - transform.TransformPoint(D2D1::Point2F()).x;
  // (Over the band's ground and under it: the bar and its times may be either side. The times last:
  // tight, they lie over the ground or the visualizer.)
  lowest(canvas, D2D1::RectF(0.0F, 0.0F, video::layout::kCanvasWidth, geometry_.ground.top));
  lowest(canvas, D2D1::RectF(0.0F, geometry_.ground.bottom, video::layout::kCanvasWidth,
                             video::layout::kCanvasHeight));
  visualiser(visualiser_area());
  find_ = true;
  const auto started = Clock::now();
  band(canvas, now, false);
  const auto drawn = Clock::now();
  tell_band(band_steps_);
  find_ = false;
  bar(canvas, now);
  times(canvas, now);
  tell_finding(drawn - started);
}

void LayoutC::tell_finding(Clock::duration band) {
  // (Each whole paint's: what the text's frost cost, the card's part and the weighing.)
  const auto ms = [](Clock::duration time) {
    return std::chrono::duration<double, std::milli>(time).count();
  };
  std::string told;
  for (std::size_t at = 0; at < layers_.size(); ++at) {
    const TextLayer::Finding& found = layers_.at(at).finding();
    if (layers_.at(at).take_news() && found.found) {
      std::format_to(
          std::back_inserter(told),
          "{}column {}: {} of {} frosted, {} text{}, card {:.2f} ms (read {} pictures later, copied out in "
          "{:.2f} ms), {} {:.2f} ms",
          told.empty() ? "" : "; ", at + 1, found.frosted, found.parts, found.black ? "black" : "white",
          found.afresh ? " (chosen afresh)" : "", ms(found.read), found.waited, ms(found.copied),
          found.again ? "the same, known in" : "weighed", ms(found.weighed));
    }
  }
  if (!told.empty()) {
    // (The picture's height tells the cast picture's from the preview's: both tell theirs.)
    VideoBoard::instance().add_event(std::format("Text, {} lines: {} (the band {:.2f} ms)",
                                                 std::lround(video::layout::kCanvasHeight * scale_), told,
                                                 ms(band)));
  }
}

bool LayoutC::band_reaches_times() const noexcept {
  return meets(geometry_.room, geometry_.times) || meets(style_->reach(), geometry_.times);
}

int LayoutC::bar_pixels(const NowPlaying& now, float scale) const noexcept {
  if (now.length <= 0.0) {
    return 0;
  }
  const double share = std::clamp(now.position / now.length, 0.0, 1.0);
  return static_cast<int>(share * static_cast<double>(geometry_.bar.width() * scale));
}

void LayoutC::fill_around_ground(ID2D1DeviceContext& canvas, const D2D1_RECT_F& whole) {
  // The ground's pixels it covers entirely (its edges' partly covered ones are blended over the fill).
  const Box& ground = geometry_.ground;
  const auto in_up = [this](float units) { return std::ceil(units * scale_) / scale_; };
  const auto in_down = [this](float units) { return std::floor(units * scale_) / scale_; };
  const D2D1_RECT_F inner = D2D1::RectF(
      std::max(whole.left, in_up(ground.left)), std::max(whole.top, in_up(ground.top)),
      std::min(whole.right, in_down(ground.right)), std::min(whole.bottom, in_down(ground.bottom)));
  if (inner.right <= inner.left || inner.bottom <= inner.top) {
    lowest(canvas, whole);
    return;
  }
  // Above, below, then either side between.
  const std::array<D2D1_RECT_F, 4> around{D2D1::RectF(whole.left, whole.top, whole.right, inner.top),
                                          D2D1::RectF(whole.left, inner.bottom, whole.right, whole.bottom),
                                          D2D1::RectF(whole.left, inner.top, inner.left, inner.bottom),
                                          D2D1::RectF(inner.right, inner.top, whole.right, inner.bottom)};
  for (const D2D1_RECT_F& area : around) {
    if (area.right > area.left && area.bottom > area.top) {
      lowest(canvas, area);
    }
  }
}

void LayoutC::paint_part(ID2D1DeviceContext& canvas, float scale, Painter::Part part, const NowPlaying& now,
                         const std::function<void(D2D1_RECT_F)>& visualiser) {
  if (!brush(canvas)) {
    return;
  }
  Box place = geometry_.visualiser;
  if (part == Painter::Part::Times) {
    place = geometry_.times;
  } else if (part == Painter::Part::Bar) {
    place = geometry_.bar;
  } else if (part == Painter::Part::Band) {
    place = geometry_.room;  // (tight, the times' row too: the times drawn again over it after)
  }
  // Widened to whole pixels: inside, everything is drawn again from the ground up (edges
  // blended as a whole paint blends them); outside, nothing is touched.
  const auto out = [scale](float units) { return std::floor(units * scale) / scale; };
  const auto in = [scale](float units) { return std::ceil(units * scale) / scale; };
  const D2D1_RECT_F whole = D2D1::RectF(out(place.left), out(place.top), in(place.right), in(place.bottom));
  canvas.PushAxisAlignedClip(whole, D2D1_ANTIALIAS_MODE_ALIASED);
  accent_ = accent();
  scale_ = scale;
  find_ = false;
  // (Under the band's opaque ground the background would be drawn over at once: filled only around it.)
  const bool grounded =
      part == Painter::Part::Band ||
      (part == Painter::Part::Times && geometry_.times_on == video::layout::TimesOn::Ground) ||
      (part == Painter::Part::Bar && wave_ != nullptr && drop_wave_ &&
       geometry_.ground.top <= geometry_.bar.top && geometry_.bar.bottom <= geometry_.ground.bottom);
  if (grounded) {
    fill_around_ground(canvas, whole);
  } else {
    lowest(canvas, whole);
  }
  switch (part) {
    case Painter::Part::Visualiser:
      visualiser(visualiser_area());
      break;
    case Painter::Part::Times:
      // (Tight beside the band, they lie over its backdrop: drawn again under them.)
      if (geometry_.times_on == video::layout::TimesOn::Ground) {
        backdrop(canvas);
      }
      times(canvas, now);
      break;
    case Painter::Part::Bar:
      // (A waveform without its background: over the band's backdrop where that lies under it.)
      if (wave_ != nullptr && drop_wave_ && geometry_.ground.top <= geometry_.bar.top &&
          geometry_.bar.bottom <= geometry_.ground.bottom) {
        backdrop(canvas);
      }
      bar(canvas, now);
      break;
    case Painter::Part::Band: {
      const auto started = Clock::now();
      band(canvas, now, std::ranges::none_of(layers_, &TextLayer::finding_pending));
      tell_band(band_steps_);
      tell_finding(Clock::now() - started);
      break;
    }
  }
  canvas.PopAxisAlignedClip();
  if (part == Painter::Part::Band) {
    times_over_cases(canvas, now);
  }
}

// The band's room may share the times' row (tight), and the cases may overhang it into the times' strip,
// drawn before it - the outermost of columns cut at the picture's side reach its corners: the times again
// there, over them, as a whole picture has them. Lit again, where the parts lit are; drawn whole, where
// the room and the cases lie.
void LayoutC::times_over_cases(ID2D1DeviceContext& canvas, const NowPlaying& now) {
  const auto times_over = [&](const Box& area) {
    canvas.PushAxisAlignedClip(D2D1::RectF(area.left, area.top, area.right, area.bottom),
                               D2D1_ANTIALIAS_MODE_ALIASED);
    times(canvas, now);
    canvas.PopAxisAlignedClip();
  };
  if (relit_.has_value()) {
    const CoverStyle::Relit& parts = *relit_;
    for (std::size_t at = 0; at < parts.count; ++at) {
      if (meets(parts.parts.at(at), geometry_.times)) {
        times_over(parts.parts.at(at));
      }
    }
  } else if (meets(geometry_.room, geometry_.times)) {
    times_over(geometry_.room);  // (the times wholly in it: once, their edges never drawn twice)
  } else if (meets(style_->reach(), geometry_.times)) {
    times_over(style_->reach());
  }
}

}  // namespace foc::layout
