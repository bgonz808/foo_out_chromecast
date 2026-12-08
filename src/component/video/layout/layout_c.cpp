#include "layout_c.h"

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>

#include "component/video/layout_colours.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/contrast.h"
#include "core/video/layout/litany.h"

namespace foc::layout {
namespace {

using Microsoft::WRL::ComPtr;
using video::layout::Box;
using video::layout::Line;

constexpr std::uint32_t kBackground = 0x0E0F13;
constexpr std::uint32_t kPanel = 0x16181F;  // the band, with no cover to make its backdrop of
constexpr std::uint32_t kBright = 0xF2F4F8;
constexpr std::uint32_t kText = 0xD6DAE2;
constexpr std::uint32_t kDim = 0xA8AEBC;
constexpr std::uint32_t kTrack = 0x2A2E39;
constexpr std::uint32_t kScrim = 0x08080C;
constexpr std::uint32_t kBlack = 0x000000;
constexpr float kShadowAlpha = 0.63F;
constexpr float kShadowOffset = 2.0F;
constexpr float kScrimPad = 12.0F;
constexpr float kScrimRadius = 8.0F;
// The contrast a scrim aims at: WCAG's 4.5:1 and room for the encoder (4:2:0, limited range,
// quantized), which moves colors a few levels - measured 4.36-4.69:1 on decoded frames when it
// aimed at 4.5:1 exactly (2026-12-07, C3 over a bright cover).
constexpr double kScrimAim = 5.0;
constexpr float kBarRadius = 4.0F;
constexpr float kBadgeHeight = 36.0F;
constexpr float kBadgePad = 12.0F;
constexpr float kBadgeGap = 10.0F;
constexpr float kBadgeRadius = 9.0F;
constexpr float kBadgeOutline = 2.0F;
constexpr float kBadgeFill = 0.35F;
constexpr float kBadgeAbove = 14.0F;            // between the last line and the badges
constexpr float kBadgePads = 2.0F * kBadgePad;  // a badge's, both sides
constexpr float kScrimEnds = kScrimPad / 2.0F;  // the badges' scrim, past each end
constexpr float kSameRoom = 0.5F;               // a label laid out in a width this near is not laid out again
// A cover out of the band is kept on the card this long (the band worker hands it again only
// after half that: band_worker.cpp).
constexpr std::chrono::seconds kKeptOutOfBand{60};
// The lines, by Line: their heights and colors.
constexpr std::array<float, video::layout::kTextLines> kHeights{66.0F, 48.0F, 44.0F, 32.0F, 32.0F};
constexpr std::array<std::uint32_t, video::layout::kTextLines> kColours{kBright, kText, kText, kDim, kDim};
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

}  // namespace

LayoutC::LayoutC(const LayoutChoice& choice, std::unique_ptr<CoverStyle> style)
    : style_(std::move(style)),
      geometry_(video::layout::band_geometry(choice.shape())),
      backdrop_crop_(video::layout::fill_crop(geometry_.band, 1.0F, 1.0F)),
      cover_crop_(video::layout::fill_crop(geometry_.cover, 1.0F, 1.0F)),
      fill_(choice.place() == video::layout::CoverPlace::Fill),
      over_(choice.arrangement == video::layout::Arrangement::Over || fill_) {}

bool LayoutC::prepare_text() {
  if (text_factory_ != nullptr) {
    return true;
  }
  ComPtr<IUnknown> made;
  if (DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, kTextFactoryId, &made) < 0 ||
      made.As(&text_factory_) < 0) {
    return false;
  }
  constexpr std::array<float, kFormats> kSizes{50.0F, 36.0F, 30.0F, 24.0F, 21.0F};
  constexpr std::array<DWRITE_FONT_WEIGHT, kFormats> kWeights{
      DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_WEIGHT_NORMAL,
      DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_WEIGHT_SEMI_BOLD};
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

void LayoutC::forget_target() {
  brush_.Reset();
  backdrop_.Reset();
  style_->forget_target();
}

D2D1_RECT_F LayoutC::visualiser_area() const noexcept {
  return rect(geometry_.visualiser);
}

void LayoutC::set_cover(ID2D1DeviceContext& target, const CoverPixels& cover) {
  constexpr UINT kBytesPerPixel = 4;
  style_->set_current(target, cover);
  backdrop_.Reset();
  backdrop_bright_ = {};
  cover_bright_ = {};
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
  litany_ = litany;
}

void LayoutC::set_band(ID2D1DeviceContext& target, const BandPlan& plan) {
  const auto take = [this, &target](std::span<const SlotCover> slots, std::span<std::uint64_t> keys) {
    for (std::size_t at = 0; at < slots.size(); ++at) {
      keys[at] = slots[at].key;
      if (slots[at].pixels != nullptr) {
        style_->keep(target, slots[at].key, *slots[at].pixels);
      }
    }
  };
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
                                  float height, DWRITE_TEXT_ALIGNMENT alignment) {
  if (text.empty() || text_factory_ == nullptr) {
    return nullptr;
  }
  Label& kept = labels_.at(place);
  if (kept.layout == nullptr || kept.text != text || std::fabs(kept.room - room) > kSameRoom ||
      kept.alignment != alignment) {
    kept.layout.Reset();
    if (text_factory_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()),
                                        formats_.at(static_cast<std::size_t>(format)).Get(),
                                        std::max(room, 1.0F), height, &kept.layout) < 0) {
      return nullptr;
    }
    kept.layout->SetTextAlignment(alignment);
    if (format == Format::Badge) {
      kept.layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    DWRITE_TEXT_METRICS metrics{};
    if (kept.layout->GetMetrics(&metrics) >= 0) {
      kept.offset = metrics.left;
      kept.width = metrics.width;
    }
    kept.text = text;
    kept.room = room;
    kept.alignment = alignment;
  }
  return &kept;
}

std::uint32_t LayoutC::ground_under(const Box& box) const noexcept {
  std::uint32_t ground = kPanel;
  if (backdrop_bright_.known) {
    ground = video::layout::brightest_in(backdrop_bright_,
                                         video::layout::share_of(box, geometry_.band, backdrop_crop_));
  }
  if (over_ && cover_bright_.known) {
    const Box on_cover = overlap(box, geometry_.cover);
    if (!on_cover.empty()) {
      ground = video::layout::brighter(
          ground, video::layout::brightest_in(
                      cover_bright_, video::layout::share_of(on_cover, geometry_.cover, cover_crop_)));
    }
  }
  return ground;
}

void LayoutC::backdrop(ID2D1DeviceContext& canvas) {
  if (backdrop_ == nullptr) {
    fill(canvas, rect(geometry_.band), kPanel);
    return;
  }
  const D2D1_SIZE_F size = backdrop_->GetSize();
  const D2D1_RECT_F source =
      D2D1::RectF(backdrop_crop_.left * size.width, backdrop_crop_.top * size.height,
                  backdrop_crop_.right * size.width, backdrop_crop_.bottom * size.height);
  const D2D1_RECT_F place = rect(geometry_.band);
  canvas.DrawBitmap(backdrop_.Get(), &place, 1.0F, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, &source,
                    nullptr);
}

void LayoutC::bar(ID2D1DeviceContext& canvas, const NowPlaying& now) {
  const Box& place = geometry_.bar;
  brush_->SetColor(D2D1::ColorF(kTrack));
  canvas.FillRoundedRectangle(D2D1::RoundedRect(rect(place), kBarRadius, kBarRadius), brush_.Get());
  if (now.length > 0.0) {
    const auto share = static_cast<float>(std::clamp(now.position / now.length, 0.0, 1.0));
    brush_->SetColor(D2D1::ColorF(accent_));
    canvas.FillRoundedRectangle(
        D2D1::RoundedRect(
            D2D1::RectF(place.left, place.top, place.left + (place.width() * share), place.bottom),
            kBarRadius, kBarRadius),
        brush_.Get());
  }
}

void LayoutC::times(ID2D1DeviceContext& canvas, const NowPlaying& now) {
  const Box& place = geometry_.times;
  const D2D1_POINT_2F at = D2D1::Point2F(place.left, place.top);
  brush_->SetColor(D2D1::ColorF(kText));
  if (const Label* elapsed = laid_out(kElapsedPlace, Format::Small, now.elapsed, place.width(),
                                      place.height(), DWRITE_TEXT_ALIGNMENT_LEADING);
      elapsed != nullptr) {
    canvas.DrawTextLayout(at, elapsed->layout.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
  }
  if (const Label* total = laid_out(kTotalPlace, Format::Small, now.total, place.width(), place.height(),
                                    DWRITE_TEXT_ALIGNMENT_TRAILING);
      total != nullptr) {
    canvas.DrawTextLayout(at, total->layout.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
  }
}

void LayoutC::line(ID2D1DeviceContext& canvas, const Label& label, float left, float top, float height,
                   std::uint32_t colour) {
  // The scrim: as dark as the brightest of what lies under the text needs for 4.5:1.
  const float text_left = left + label.offset;
  const Box scrim{.left = text_left - kScrimPad,
                  .top = top,
                  .right = text_left + label.width + kScrimPad,
                  .bottom = top + height};
  const float alpha = video::layout::scrim_alpha(colour, ground_under(scrim), kScrim, kScrimAim);
  if (alpha > 0.0F) {
    brush_->SetColor(D2D1::ColorF(kScrim, alpha));
    canvas.FillRoundedRectangle(D2D1::RoundedRect(rect(scrim), kScrimRadius, kScrimRadius), brush_.Get());
  }
  brush_->SetColor(D2D1::ColorF(kBlack, kShadowAlpha));
  canvas.DrawTextLayout(D2D1::Point2F(left + kShadowOffset, top + kShadowOffset), label.layout.Get(),
                        brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
  brush_->SetColor(D2D1::ColorF(colour));
  canvas.DrawTextLayout(D2D1::Point2F(left, top), label.layout.Get(), brush_.Get(),
                        D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void LayoutC::badge_row(ID2D1DeviceContext& canvas, float left, float top, float right_edge, bool right) {
  // As many badges as the column has room for, in order; the rest are left out.
  std::array<const Label*, video::layout::kBadges> badges{};
  float row = 0.0F;
  for (std::size_t at = 0; at < badges.size(); ++at) {
    const Label* badge = laid_out(kBadgePlace + at, Format::Badge, litany_.badges.at(at), right_edge - left,
                                  kBadgeHeight, DWRITE_TEXT_ALIGNMENT_LEADING);
    const float wider = badge == nullptr ? 0.0F : (row > 0.0F ? kBadgeGap : 0.0F) + badge->width + kBadgePads;
    if (badge != nullptr && row + wider <= right_edge - left) {
      badges.at(at) = badge;
      row += wider;
    }
  }
  float place = right ? right_edge - row : left;
  const Box scrim{.left = place - kScrimEnds,
                  .top = top,
                  .right = place + row + kScrimEnds,
                  .bottom = top + kBadgeHeight};
  const float alpha = video::layout::scrim_alpha(kText, ground_under(scrim), kScrim, kScrimAim);
  if (alpha > 0.0F) {
    brush_->SetColor(D2D1::ColorF(kScrim, alpha));
    canvas.FillRoundedRectangle(D2D1::RoundedRect(rect(scrim), kScrimRadius, kScrimRadius), brush_.Get());
  }
  for (const Label* badge : badges) {
    if (badge == nullptr) {
      continue;
    }
    const float width = badge->width + kBadgePads;
    const D2D1_ROUNDED_RECT shape = D2D1::RoundedRect(
        D2D1::RectF(place, top, place + width, top + kBadgeHeight), kBadgeRadius, kBadgeRadius);
    brush_->SetColor(D2D1::ColorF(kBlack, kBadgeFill));
    canvas.FillRoundedRectangle(shape, brush_.Get());
    brush_->SetColor(D2D1::ColorF(accent_));
    canvas.DrawRoundedRectangle(shape, brush_.Get(), kBadgeOutline);
    brush_->SetColor(D2D1::ColorF(kText));
    canvas.DrawTextLayout(D2D1::Point2F(place + kBadgePad - badge->offset, top), badge->layout.Get(),
                          brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    place += width + kBadgeGap;
  }
}

void LayoutC::column(ID2D1DeviceContext& canvas, const Box& area, std::size_t first, std::size_t last,
                     bool badges, bool right) {
  const bool any_badge =
      badges && std::ranges::any_of(litany_.badges, [](const std::wstring& badge) { return !badge.empty(); });
  float block = 0.0F;
  for (std::size_t at = first; at <= last; ++at) {
    block += litany_.lines.at(at).empty() ? 0.0F : kHeights.at(at);
  }
  const bool any_line = block > 0.0F;
  if (any_badge) {
    block += (any_line ? kBadgeAbove : 0.0F) + kBadgeHeight;
  }
  const float spare = (area.height() - block) / 2.0F;
  float top = area.top + spare;
  const DWRITE_TEXT_ALIGNMENT alignment =
      right ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING;
  for (std::size_t at = first; at <= last; ++at) {
    const std::wstring& text = litany_.lines.at(at);
    if (text.empty()) {
      continue;
    }
    Format format = Format::Small;
    if (at == index_of(Line::Title)) {
      format = Format::Title;
    } else if (at == index_of(Line::Artist)) {
      format = Format::Artist;
    } else if (at == index_of(Line::Album)) {
      format = Format::Album;
    }
    if (const Label* label = laid_out(at, format, text, area.width(), kHeights.at(at), alignment);
        label != nullptr) {
      line(canvas, *label, area.left, top, kHeights.at(at), kColours.at(at));
    }
    top += kHeights.at(at);
  }
  if (any_badge) {
    badge_row(canvas, area.left, top + (any_line ? kBadgeAbove : 0.0F), area.right, right);
  }
}

void LayoutC::paint(ID2D1DeviceContext& canvas, const NowPlaying& now,
                    const std::function<void(D2D1_RECT_F)>& visualiser) {
  if (!brush(canvas)) {
    return;
  }
  accent_ = as_rgb(layout_accent());
  fill(canvas, D2D1::RectF(0.0F, 0.0F, video::layout::kCanvasWidth, geometry_.band.top), kBackground);
  visualiser(visualiser_area());
  bar(canvas, now);
  times(canvas, now);
  backdrop(canvas);
  style_->draw(canvas, geometry_, fill_, std::span(history_).first(history_count_),
               std::span(next_).first(next_count_));
  if (!now.playing) {
    static const std::wstring nothing = L"Nothing is playing";
    const Box& area = geometry_.text;
    constexpr std::size_t kArtist = 1;
    if (const Label* label = laid_out(kNothingPlace, Format::Artist, nothing, area.width(),
                                      kHeights.at(kArtist), DWRITE_TEXT_ALIGNMENT_LEADING);
        label != nullptr) {
      const float spare = (area.height() - kHeights.at(kArtist)) / 2.0F;
      line(canvas, *label, area.left, area.top + spare, kHeights.at(kArtist), kDim);
    }
    return;
  }
  if (geometry_.split()) {
    column(canvas, geometry_.text, index_of(Line::Title), index_of(Line::Album), false, true);
    column(canvas, geometry_.text_after, index_of(Line::Numbers), index_of(Line::Label), true, false);
  } else {
    column(canvas, geometry_.text, index_of(Line::Title), index_of(Line::Label), true, false);
  }
}

int LayoutC::bar_pixels(const NowPlaying& now, float scale) const noexcept {
  if (now.length <= 0.0) {
    return 0;
  }
  const double share = std::clamp(now.position / now.length, 0.0, 1.0);
  return static_cast<int>(share * static_cast<double>(geometry_.bar.width() * scale));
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
  }
  // Widened to whole pixels: inside, everything is drawn again from the ground up (edges
  // blended as a whole paint blends them); outside, nothing is touched.
  const auto out = [scale](float units) { return std::floor(units * scale) / scale; };
  const auto in = [scale](float units) { return std::ceil(units * scale) / scale; };
  const D2D1_RECT_F whole = D2D1::RectF(out(place.left), out(place.top), in(place.right), in(place.bottom));
  canvas.PushAxisAlignedClip(whole, D2D1_ANTIALIAS_MODE_ALIASED);
  fill(canvas, whole, kBackground);
  accent_ = as_rgb(layout_accent());
  switch (part) {
    case Painter::Part::Visualiser:
      visualiser(visualiser_area());
      break;
    case Painter::Part::Times:
      times(canvas, now);
      break;
    case Painter::Part::Bar:
      bar(canvas, now);
      break;
  }
  canvas.PopAxisAlignedClip();
}

}  // namespace foc::layout
