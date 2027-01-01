#include "flat_style.h"

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <d2d1helper.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/case_motion.h"
#include "core/video/layout/case_view.h"
#include "core/video/layout/cover_stack.h"
#include "core/video/layout/fill_mask.h"

namespace foc::layout {
namespace {

using Microsoft::WRL::ComPtr;
using video::layout::Box;

constexpr std::uint32_t kBlack = 0x000000;
constexpr std::uint32_t kPlaceholder = 0x2A2E39;  // a release with no cover
constexpr std::uint32_t kEdge = 0xC8CDD7;
constexpr float kEdgeAlpha = 0.5F;
constexpr float kEdgeWidth = 1.5F;
constexpr float kHistoryDim = 0.45F;  // the releases played before: further back in the picture
constexpr float kNextDim = 0.2F;
constexpr float kFillRadius = 16.0F;
// The Fill cover's edge, at 1080p: Soft's feather, its corners' radius (a feathered edge reads smaller:
// a little rounder), how far Frost's blur reaches in past the edge, and how blurred the art is there.
constexpr float kFillFeather = 16.0F;
constexpr float kFillMaskRound = 20.0F;
constexpr float kFrostDepth = 72.0F;
constexpr float kFrostSigma = 14.0F;
constexpr float kLeastScale = 0.01F;  // (a cover drawn this small: as small as is reckoned with)
constexpr float kSlotReach = 8.0F;    // a shadow's offset
constexpr float kCurrentReach = 14.0F;
constexpr float kShadowCorner = 2.0F;  // a square cover's shadow: its corners barely rounded
// A slot's soft shadow: a bitmap this many pixels a side, its edge fading over twice the margin's
// pixels (the cover's edge at the margin), at most this dark.
constexpr std::uint32_t kShadowSide = 128;
constexpr float kShadowMargin = 8.0F;
constexpr float kShadowAlpha = 0.4F;
constexpr float kLeastTurn = 0.001F;  // (radians: less, not turned)
constexpr UINT kBytesPerPixel = 4;

D2D1_RECT_F rect(const Box& box) noexcept {
  return D2D1::RectF(box.left, box.top, box.right, box.bottom);
}

ComPtr<ID2D1Bitmap> make_bitmap(ID2D1DeviceContext& target, const CoverPixels& cover) {
  ComPtr<ID2D1Bitmap> made;
  if (!cover.pixels.empty() && cover.width > 0 && cover.height > 0) {
    (void)target.CreateBitmap(
        D2D1::SizeU(cover.width, cover.height), cover.pixels.data(), cover.width * kBytesPerPixel,
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
        &made);
  }
  return made;
}

}  // namespace

void FlatStyle::forget_target() noexcept {
  soft_shadow_.Reset();
  black_.Reset();
  placeholder_.Reset();
  fill_mask_.Reset();
  sharp_mask_.Reset();
  mask_size_ = {};
  frosted_.Reset();
  frosted_brush_.Reset();
  for (Kept& kept : kept_) {
    kept = Kept{};
  }
  brush_.Reset();
  current_.Reset();
  current_brush_.Reset();
}

void FlatStyle::retune(ID2D1DeviceContext& target, const CaseLook& look,
                       const video::layout::BandGeometry& geometry, float scale, bool fill,
                       const CoverLay& lay) {
  static_cast<void>(target);
  static_cast<void>(look);
  static_cast<void>(geometry);
  static_cast<void>(scale);
  static_cast<void>(fill);
  relay(lay);
}

void FlatStyle::relay(const CoverLay& lay) noexcept {
  lay_ = lay;
  stack_ = video::layout::stack_look(lay.overlap, lay.scatter, lay.askew, lay.perspective);
  // (The Fill cover's masks made again for its edge as it is next drawn.)
  fill_mask_.Reset();
  sharp_mask_.Reset();
  mask_size_ = {};
  frosted_.Reset();
  frosted_brush_.Reset();
}

bool FlatStyle::brush(ID2D1DeviceContext& target) {
  return brush_ != nullptr || target.CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush_) >= 0;
}

FlatStyle::Kept* FlatStyle::find(std::uint64_t key) noexcept {
  if (key == 0) {
    return nullptr;
  }
  const auto found = std::ranges::find(kept_, key, &Kept::key);
  return found != kept_.end() ? &*found : nullptr;
}

void FlatStyle::set_current(ID2D1DeviceContext& target, const CoverPixels& cover) {
  current_brush_.Reset();
  frosted_.Reset();  // (blurred again from the new cover when next drawn)
  frosted_brush_.Reset();
  current_ = make_bitmap(target, cover);
  if (current_ != nullptr) {
    (void)static_cast<ID2D1RenderTarget&>(target).CreateBitmapBrush(
        current_.Get(),
        D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR),
        D2D1::BrushProperties(), &current_brush_);
  }
}

void FlatStyle::keep(ID2D1DeviceContext& target, std::uint64_t key, const CoverPixels& cover,
                     const std::shared_ptr<const video::layout::ReleaseText>& text) {
  static_cast<void>(text);  // (flat covers have no inlay)
  if (key == 0) {
    return;
  }
  if (Kept* const known = find(key)) {
    // Kept already: made again only at another size (the layout's slots changed).
    const D2D1_SIZE_U size = known->bitmap != nullptr ? known->bitmap->GetPixelSize() : D2D1_SIZE_U{};
    if (size.width != cover.width || size.height != cover.height) {
      known->bitmap = make_bitmap(target, cover);
    }
    return;
  }
  // A free place, else the one out of the band the longest.
  Kept* place = nullptr;
  for (Kept& kept : kept_) {
    if (kept.key == 0) {
      place = &kept;
      break;
    }
    if (!kept.shown && (place == nullptr || kept.left_at < place->left_at)) {
      place = &kept;
    }
  }
  if (place == nullptr) {
    return;  // (cannot be: there are more places than slots)
  }
  *place = Kept{.bitmap = make_bitmap(target, cover), .left_at = Clock::now(), .key = key, .shown = false};
}

void FlatStyle::shadow(ID2D1DeviceContext& target, const Box& box, float reach, float corner) {
  constexpr std::array<float, 3> kAlphas{0.22F, 0.12F, 0.06F};
  constexpr float kAcross = 0.6F;  // of the reach, to the right; all of it down
  constexpr float kLayers = 3.0F;
  float spread = 0.0F;
  for (const float alpha : kAlphas) {
    brush_->SetColor(D2D1::ColorF(kBlack, alpha * ground_share_));
    const D2D1_RECT_F place =
        D2D1::RectF(box.left + (reach * kAcross) - spread, box.top + reach - spread,
                    box.right + (reach * kAcross) + spread, box.bottom + reach + spread);
    target.FillRoundedRectangle(D2D1::RoundedRect(place, spread + corner, spread + corner), brush_.Get());
    spread += reach / kLayers;
  }
}

void FlatStyle::picture(ID2D1DeviceContext& target, const Box& box, ID2D1Bitmap& bitmap) {
  const D2D1_SIZE_F size = bitmap.GetSize();
  const Box crop = video::layout::fill_crop(box, size.width, size.height);
  const D2D1_RECT_F source = D2D1::RectF(crop.left * size.width, crop.top * size.height,
                                         crop.right * size.width, crop.bottom * size.height);
  const D2D1_RECT_F place = rect(box);
  target.DrawBitmap(&bitmap, &place, 1.0F, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, &source, nullptr);
}

bool FlatStyle::plain_bitmaps(ID2D1DeviceContext& target) {
  if (soft_shadow_ != nullptr && black_ != nullptr && placeholder_ != nullptr) {
    return true;
  }
  const D2D1_BITMAP_PROPERTIES colours =
      D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
  // The shadow: black, its edge soft (fill_mask.h's feather) from the bitmap's edge to kShadowSide's
  // share in - drawn over the cover's box widened by that share's margin.
  std::array<std::uint32_t, static_cast<std::size_t>(kShadowSide) * kShadowSide> shade{};
  constexpr float kMiddle = 0.5F;
  constexpr float kAlphaMost = 255.0F;
  constexpr unsigned kAlphaShift = 24;
  const video::layout::FillMask soft{.feather = 2.0F * kShadowMargin, .round = kShadowMargin};
  for (std::uint32_t down = 0; down < kShadowSide; ++down) {
    for (std::uint32_t across = 0; across < kShadowSide; ++across) {
      const float alpha =
          video::layout::fill_alpha(static_cast<float>(across) + kMiddle, static_cast<float>(down) + kMiddle,
                                    kShadowSide, kShadowSide, soft) *
          kShadowAlpha;
      shade.at((static_cast<std::size_t>(down) * kShadowSide) + across) =
          static_cast<std::uint32_t>(std::lround(alpha * kAlphaMost)) << kAlphaShift;
    }
  }
  constexpr std::uint32_t kOpaque = 0xFF000000U;
  const std::array<std::uint32_t, 4> black{kOpaque, kOpaque, kOpaque, kOpaque};
  const std::uint32_t empty = kOpaque | kPlaceholder;
  const std::array<std::uint32_t, 4> placeholder{empty, empty, empty, empty};
  constexpr UINT kPlainSide = 2;
  return target.CreateBitmap(D2D1::SizeU(kShadowSide, kShadowSide), shade.data(),
                             kShadowSide * kBytesPerPixel, colours, &soft_shadow_) >= 0 &&
         target.CreateBitmap(D2D1::SizeU(kPlainSide, kPlainSide), black.data(), kPlainSide * kBytesPerPixel,
                             colours, &black_) >= 0 &&
         target.CreateBitmap(D2D1::SizeU(kPlainSide, kPlainSide), placeholder.data(),
                             kPlainSide * kBytesPerPixel, colours, &placeholder_) >= 0;
}

void FlatStyle::slot(ID2D1DeviceContext& target, const video::layout::BandGeometry& geometry, std::size_t at,
                     bool history, std::uint64_t key, float dim) {
  const Box& slot_box = history ? geometry.history.at(at) : geometry.next.at(at);
  const video::layout::StackPose pose =
      video::layout::stack_pose(stack_, static_cast<std::uint32_t>(at), geometry.rows, key);
  const float cell = slot_box.width();
  const Box box{.left = slot_box.left + (pose.across * cell),
                .top = slot_box.top + (pose.down * cell),
                .right = slot_box.right + (pose.across * cell),
                .bottom = slot_box.bottom + (pose.down * cell)};
  const D2D1_POINT_2F middle = D2D1::Point2F((box.left + box.right) / 2.0F, (box.top + box.bottom) / 2.0F);
  // Turned in the picture's plane about its middle; and away (perspective), its side toward the
  // current cover going back - left of the middle, its right side; right of it, its left.
  D2D1::Matrix3x2F kept;
  target.GetTransform(&kept);
  const D2D1::Matrix3x2F turned =
      D2D1::Matrix3x2F::Rotation(pose.roll / video::layout::kRadiansPerDegree, middle) * kept;
  const float away = (history ? 1.0F : -1.0F) * stack_.perspective;
  const bool flat = std::fabs(away) < kLeastTurn;
  const D2D1_MATRIX_4X4_F perspective =
      D2D1::Matrix4x4F::Translation(-middle.x, -middle.y, 0.0F) *
      D2D1::Matrix4x4F::RotationY(away / video::layout::kRadiansPerDegree) *
      D2D1::Matrix4x4F::PerspectiveProjection(video::layout::kViewDistance * cell) *
      D2D1::Matrix4x4F::Translation(middle.x, middle.y, 0.0F);
  const D2D1_MATRIX_4X4_F* seen = flat ? nullptr : &perspective;
  // The shadow: the cover's shape as drawn (the same transforms), moved down and right on the screen.
  constexpr float kAcross = 0.6F;  // of the reach, to the right; all of it down
  const float margin = cell * kShadowMargin / (static_cast<float>(kShadowSide) - (2.0F * kShadowMargin));
  target.SetTransform(D2D1::Matrix3x2F::Rotation(pose.roll / video::layout::kRadiansPerDegree, middle) *
                      D2D1::Matrix3x2F::Translation(kSlotReach * kAcross, kSlotReach) * kept);
  const D2D1_RECT_F shade_place =
      D2D1::RectF(box.left - margin, box.top - margin, box.right + margin, box.bottom + margin);
  target.DrawBitmap(soft_shadow_.Get(), &shade_place, ground_share_, D2D1_INTERPOLATION_MODE_LINEAR, nullptr,
                    seen);
  // The cover (or a release with none), dimmed, its edge.
  target.SetTransform(turned);
  const D2D1_RECT_F place = rect(box);
  const Kept* found = find(key);
  if (found != nullptr && found->bitmap != nullptr) {
    const D2D1_SIZE_F size = found->bitmap->GetSize();
    const Box crop = video::layout::fill_crop(box, size.width, size.height);
    const D2D1_RECT_F source = D2D1::RectF(crop.left * size.width, crop.top * size.height,
                                           crop.right * size.width, crop.bottom * size.height);
    // (High-quality cubic takes no perspective: Direct2D draws nothing more until flushed.)
    target.DrawBitmap(found->bitmap.Get(), &place, 1.0F,
                      flat ? D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC : D2D1_INTERPOLATION_MODE_LINEAR,
                      &source, seen);
  } else {
    target.DrawBitmap(placeholder_.Get(), &place, 1.0F, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, nullptr,
                      seen);
  }
  if (dim > 0.0F) {
    target.DrawBitmap(black_.Get(), &place, dim, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, nullptr, seen);
  }
  if (flat) {  // (turned away, the edge is left out: a stroke takes no perspective)
    brush_->SetColor(D2D1::ColorF(kEdge, kEdgeAlpha));
    target.DrawRectangle(place, brush_.Get(), kEdgeWidth);
  }
  target.SetTransform(kept);
}

void FlatStyle::draw(ID2D1DeviceContext& target, const video::layout::BandGeometry& geometry, bool fill,
                     std::span<const std::uint64_t> history, std::span<const std::uint64_t> next,
                     double seconds) {
  static_cast<void>(seconds);  // (still)
  if (!brush(target)) {
    return;
  }
  // Which kept covers are in the band now; one that has just left it starts its wait.
  const Clock::time_point now = Clock::now();
  for (Kept& kept : kept_) {
    const bool shown = kept.key != 0 && (std::ranges::find(history, kept.key) != history.end() ||
                                         std::ranges::find(next, kept.key) != next.end());
    if (kept.shown && !shown) {
      kept.left_at = now;
    }
    kept.shown = shown;
  }
  // (The furthest first: overlapped or scattered, the nearer covers lie over them.)
  if (plain_bitmaps(target)) {
    const std::size_t history_slots = std::min<std::size_t>(history.size(), geometry.slots);
    for (std::size_t at = history_slots; at-- > 0;) {
      slot(target, geometry, at, true, history[at], kHistoryDim);
    }
    const std::size_t next_slots = std::min<std::size_t>(next.size(), geometry.slots);
    for (std::size_t at = next_slots; at-- > 0;) {
      slot(target, geometry, at, false, next[at], kNextDim);
    }
  }
  draw_current(target, geometry.cover, fill);
}

void FlatStyle::draw_current(ID2D1DeviceContext& target, const Box& cover, bool fill) {
  if (!brush(target)) {
    return;
  }
  if (fill) {
    draw_fill(target, cover);
    return;
  }
  shadow(target, cover, kCurrentReach, kShadowCorner);
  if (current_ != nullptr) {
    picture(target, cover, *current_.Get());
  } else {
    brush_->SetColor(D2D1::ColorF(kPlaceholder));
    target.FillRectangle(rect(cover), brush_.Get());
  }
  brush_->SetColor(D2D1::ColorF(kEdge, kEdgeAlpha));
  target.DrawRectangle(rect(cover), brush_.Get(), kEdgeWidth);
}

ComPtr<ID2D1Bitmap> FlatStyle::make_mask(ID2D1DeviceContext& target, D2D1_SIZE_U size,
                                         const video::layout::FillMask& mask) {
  constexpr float kOpaque = 255.0F;
  constexpr float kMiddle = 0.5F;
  mask_pixels_.resize(static_cast<std::size_t>(size.width) * size.height);
  const auto width = static_cast<float>(size.width);
  const auto height = static_cast<float>(size.height);
  for (std::uint32_t down = 0; down < size.height; ++down) {
    for (std::uint32_t across = 0; across < size.width; ++across) {
      const float alpha = video::layout::fill_alpha(static_cast<float>(across) + kMiddle,
                                                    static_cast<float>(down) + kMiddle, width, height, mask);
      mask_pixels_.at((static_cast<std::size_t>(down) * size.width) + across) =
          static_cast<std::uint8_t>(std::lround(alpha * kOpaque));
    }
  }
  ComPtr<ID2D1Bitmap> made;
  (void)target.CreateBitmap(
      size, mask_pixels_.data(), size.width,
      D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &made);
  return made;
}

bool FlatStyle::fill_masks(ID2D1DeviceContext& target, D2D1_SIZE_U size, float scale) {
  const bool frosted = (lay_.fill_edge & video::layout::fill_edge::kFrost) != 0;
  if (fill_mask_ != nullptr && (!frosted || sharp_mask_ != nullptr) && mask_size_.width == size.width &&
      mask_size_.height == size.height) {
    return true;
  }
  const bool soft = (lay_.fill_edge & video::layout::fill_edge::kSoft) != 0;
  const bool fade = (lay_.fill_edge & video::layout::fill_edge::kFade) != 0;
  const bool rounded = (lay_.fill_edge & video::layout::fill_edge::kRounded) != 0;
  const video::layout::FillMask edge{.feather = soft ? kFillFeather * scale : 0.0F,
                                     .round = rounded ? (soft ? kFillMaskRound : kFillRadius) * scale : 0.0F,
                                     .fade = fade};
  fill_mask_ = make_mask(target, size, edge);
  sharp_mask_.Reset();
  if (frosted) {
    // (The sharp art gives way to the blurred further in; faded, to nothing at the far left.)
    video::layout::FillMask sharp = edge;
    sharp.feather += kFrostDepth * scale;
    sharp.fade_least = 0.0F;
    sharp_mask_ = make_mask(target, size, sharp);
  }
  mask_size_ = size;
  return fill_mask_ != nullptr && (!frosted || sharp_mask_ != nullptr);
}

bool FlatStyle::frost(ID2D1DeviceContext& target, float sigma) {
  constexpr float kSameSigma = 0.5F;  // (pixels: within it, the frost made already)
  if (frosted_brush_ != nullptr && std::fabs(frosted_sigma_ - sigma) < kSameSigma) {
    return true;
  }
  frosted_.Reset();
  frosted_brush_.Reset();
  const D2D1_SIZE_U size = current_->GetPixelSize();
  ComPtr<ID2D1Effect> blur;
  if (target.CreateBitmap(size, nullptr, 0,
                          D2D1::BitmapProperties1(
                              D2D1_BITMAP_OPTIONS_TARGET,
                              D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                          &frosted_) < 0 ||
      target.CreateEffect(CLSID_D2D1GaussianBlur, &blur) < 0) {
    frosted_.Reset();
    return false;
  }
  // (Drawn once into a bitmap of its own: the target and its transform as they were after.)
  blur->SetInput(0, current_.Get());
  (void)blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, sigma);
  (void)blur->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
  ComPtr<ID2D1Image> kept;
  target.GetTarget(&kept);
  D2D1_MATRIX_3X2_F kept_transform{};
  target.GetTransform(&kept_transform);
  target.SetTarget(frosted_.Get());
  target.SetTransform(D2D1::Matrix3x2F::Identity());
  target.Clear(D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.0F));
  target.DrawImage(blur.Get());
  target.SetTarget(kept.Get());
  target.SetTransform(kept_transform);
  if (static_cast<ID2D1RenderTarget&>(target).CreateBitmapBrush(
          frosted_.Get(),
          D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                      D2D1_BITMAP_INTERPOLATION_MODE_LINEAR),
          &frosted_brush_) < 0) {
    frosted_.Reset();
    return false;
  }
  frosted_sigma_ = sigma;
  return true;
}

void FlatStyle::draw_fill(ID2D1DeviceContext& target, const Box& cover) {
  if (current_brush_ == nullptr) {
    return;  // (no cover: the backdrop shows through)
  }
  // The brush's picture onto the canvas: its part cut to the middle's shape, onto the middle.
  const D2D1_SIZE_F size = current_->GetSize();
  const Box crop = video::layout::fill_crop(cover, size.width, size.height);
  const float across = cover.width() / std::max(crop.width() * size.width, 1.0F);
  const float down = cover.height() / std::max(crop.height() * size.height, 1.0F);
  const D2D1_MATRIX_3X2_F onto = D2D1::Matrix3x2F::Scale(across, down) *
                                 D2D1::Matrix3x2F::Translation(cover.left - (crop.left * size.width * across),
                                                               cover.top - (crop.top * size.height * down));
  current_brush_->SetTransform(onto);
  const std::uint8_t edge = lay_.fill_edge;
  const bool rounded = (edge & video::layout::fill_edge::kRounded) != 0;
  const float radius = rounded ? kFillRadius : 0.0F;
  if ((edge & video::layout::fill_edge::kShadow) != 0) {
    shadow(target, cover, kCurrentReach, radius);
  }
  constexpr unsigned kMasked = unsigned{video::layout::fill_edge::kSoft} |
                               unsigned{video::layout::fill_edge::kFade} |
                               unsigned{video::layout::fill_edge::kFrost};
  // (The canvas's scale: one unit across, in pixels.)
  D2D1::Matrix3x2F transform;
  target.GetTransform(&transform);
  const float scale =
      transform.TransformPoint(D2D1::Point2F(1.0F, 0.0F)).x - transform.TransformPoint(D2D1::Point2F()).x;
  const D2D1_SIZE_U pixels = D2D1::SizeU(static_cast<std::uint32_t>(std::lround(cover.width() * scale)),
                                         static_cast<std::uint32_t>(std::lround(cover.height() * scale)));
  if ((edge & kMasked) == 0 || pixels.width == 0 || pixels.height == 0 ||
      !fill_masks(target, pixels, scale)) {
    target.FillRoundedRectangle(D2D1::RoundedRect(rect(cover), radius, radius), current_brush_.Get());
    return;
  }
  // (Masks are drawn aliased: their own edges are already smooth.)
  const D2D1_ANTIALIAS_MODE kept_mode = target.GetAntialiasMode();
  target.SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
  const D2D1_RECT_F source =
      D2D1::RectF(0.0F, 0.0F, static_cast<float>(pixels.width), static_cast<float>(pixels.height));
  const D2D1_RECT_F place = rect(cover);
  // Frost: the art blurred under the sharp art, which gives way to it toward the edge.
  if ((edge & video::layout::fill_edge::kFrost) != 0 &&
      frost(target, kFrostSigma / std::max(across, kLeastScale))) {
    frosted_brush_->SetTransform(onto);
    target.FillOpacityMask(fill_mask_.Get(), frosted_brush_.Get(), &place, &source);
    target.FillOpacityMask(sharp_mask_.Get(), current_brush_.Get(), &place, &source);
  } else {
    target.FillOpacityMask(fill_mask_.Get(), current_brush_.Get(), &place, &source);
  }
  target.SetAntialiasMode(kept_mode);
}

void FlatStyle::let_go_unused(Clock::time_point before) noexcept {
  for (Kept& kept : kept_) {
    if (kept.key != 0 && !kept.shown && kept.left_at < before) {
      kept = Kept{};
    }
  }
}

}  // namespace foc::layout
