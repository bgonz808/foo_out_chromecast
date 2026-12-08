#include "flat_style.h"

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <d2d1helper.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "core/video/layout/band_grid.h"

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
constexpr float kSlotReach = 8.0F;  // a shadow's offset
constexpr float kCurrentReach = 14.0F;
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
  for (Kept& kept : kept_) {
    kept = Kept{};
  }
  brush_.Reset();
  current_.Reset();
  current_brush_.Reset();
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
                     const video::layout::ReleaseText* text) {
  static_cast<void>(text);  // (flat covers have no inlay)
  if (key == 0 || find(key) != nullptr) {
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

void FlatStyle::shadow(ID2D1DeviceContext& target, const Box& box, float reach) {
  constexpr std::array<float, 3> kAlphas{0.22F, 0.12F, 0.06F};
  constexpr float kAcross = 0.6F;  // of the reach, to the right; all of it down
  constexpr float kLayers = 3.0F;
  constexpr float kCorner = 2.0F;
  float spread = 0.0F;
  for (const float alpha : kAlphas) {
    brush_->SetColor(D2D1::ColorF(kBlack, alpha));
    const D2D1_RECT_F place =
        D2D1::RectF(box.left + (reach * kAcross) - spread, box.top + reach - spread,
                    box.right + (reach * kAcross) + spread, box.bottom + reach + spread);
    target.FillRoundedRectangle(D2D1::RoundedRect(place, spread + kCorner, spread + kCorner), brush_.Get());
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

void FlatStyle::slot(ID2D1DeviceContext& target, const Box& box, std::uint64_t key, float dim) {
  shadow(target, box, kSlotReach);
  const Kept* kept = find(key);
  if (kept != nullptr && kept->bitmap != nullptr) {
    picture(target, box, *kept->bitmap.Get());
  } else {
    brush_->SetColor(D2D1::ColorF(kPlaceholder));
    target.FillRectangle(rect(box), brush_.Get());
  }
  if (dim > 0.0F) {
    brush_->SetColor(D2D1::ColorF(kBlack, dim));
    target.FillRectangle(rect(box), brush_.Get());
  }
  brush_->SetColor(D2D1::ColorF(kEdge, kEdgeAlpha));
  target.DrawRectangle(rect(box), brush_.Get(), kEdgeWidth);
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
  const std::size_t history_slots = std::min<std::size_t>(history.size(), geometry.slots);
  for (std::size_t at = 0; at < history_slots; ++at) {
    slot(target, geometry.history.at(at), history[at], kHistoryDim);
  }
  const std::size_t next_slots = std::min<std::size_t>(next.size(), geometry.slots);
  for (std::size_t at = 0; at < next_slots; ++at) {
    slot(target, geometry.next.at(at), next[at], kNextDim);
  }
  draw_current(target, geometry.cover, fill);
}

void FlatStyle::draw_current(ID2D1DeviceContext& target, const Box& cover, bool fill) {
  if (!brush(target)) {
    return;
  }
  if (fill) {
    if (current_brush_ == nullptr) {
      return;  // (no cover: the backdrop shows through)
    }
    // The brush's picture onto the canvas: its part cut to the middle's shape, onto the middle.
    const D2D1_SIZE_F size = current_->GetSize();
    const Box crop = video::layout::fill_crop(cover, size.width, size.height);
    const float across = cover.width() / std::max(crop.width() * size.width, 1.0F);
    const float down = cover.height() / std::max(crop.height() * size.height, 1.0F);
    current_brush_->SetTransform(D2D1::Matrix3x2F::Scale(across, down) *
                                 D2D1::Matrix3x2F::Translation(cover.left - (crop.left * size.width * across),
                                                               cover.top - (crop.top * size.height * down)));
    target.FillRoundedRectangle(D2D1::RoundedRect(rect(cover), kFillRadius, kFillRadius),
                                current_brush_.Get());
    return;
  }
  shadow(target, cover, kCurrentReach);
  if (current_ != nullptr) {
    picture(target, cover, *current_.Get());
  } else {
    brush_->SetColor(D2D1::ColorF(kPlaceholder));
    target.FillRectangle(rect(cover), brush_.Get());
  }
  brush_->SetColor(D2D1::ColorF(kEdge, kEdgeAlpha));
  target.DrawRectangle(rect(cover), brush_.Get(), kEdgeWidth);
}

void FlatStyle::let_go_unused(Clock::time_point before) noexcept {
  for (Kept& kept : kept_) {
    if (kept.key != 0 && !kept.shown && kept.left_at < before) {
      kept = Kept{};
    }
  }
}

}  // namespace foc::layout
