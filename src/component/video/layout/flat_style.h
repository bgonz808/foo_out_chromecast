// Layout C's covers drawn flat (phase 1, Direct2D): each cover cut to its square, a soft shadow
// under it and a fine edge round it; the releases played before dimmed more than those to come;
// the current cover beside the text, or filling the middle with rounded corners. The releases'
// pictures are kept on the card by their cover's key - one each, made once - and let go a while
// after they leave the band (cover_style.h).
#pragma once

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "component/video/layout/cover_style.h"
#include "core/video/layout/band_grid.h"

namespace foc::layout {

class FlatStyle final : public CoverStyle {
 public:
  void forget_target() noexcept override;
  void set_current(ID2D1DeviceContext& target, const CoverPixels& cover) override;
  void keep(ID2D1DeviceContext& target, std::uint64_t key, const CoverPixels& cover,
            const video::layout::ReleaseText* text) override;
  void draw(ID2D1DeviceContext& target, const video::layout::BandGeometry& geometry, bool fill,
            std::span<const std::uint64_t> history, std::span<const std::uint64_t> next,
            double seconds) override;
  void let_go_unused(Clock::time_point before) noexcept override;
  // The current cover alone, in `box`: beside the text, or filling the middle (the 3D style's
  // Fill draws it this way too).
  void draw_current(ID2D1DeviceContext& target, const video::layout::Box& cover, bool fill);

 private:
  struct Kept {
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
    Clock::time_point left_at;  // when it last left the band (shown: while it is in it)
    std::uint64_t key = 0;
    bool shown = false;
  };
  // Both sides' slots, and a few more: a band moving on keeps the releases it shows.
  static constexpr std::size_t kKept = (2 * video::layout::kMostSlots) + 8;

  [[nodiscard]] bool brush(ID2D1DeviceContext& target);
  [[nodiscard]] Kept* find(std::uint64_t key) noexcept;
  // One release's cover in its slot, dimmed by `dim` (0-1 of black over it).
  void slot(ID2D1DeviceContext& target, const video::layout::Box& box, std::uint64_t key, float dim);
  void shadow(ID2D1DeviceContext& target, const video::layout::Box& box, float reach);
  static void picture(ID2D1DeviceContext& target, const video::layout::Box& box, ID2D1Bitmap& bitmap);

  std::array<Kept, kKept> kept_;
  Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap> current_;
  Microsoft::WRL::ComPtr<ID2D1BitmapBrush> current_brush_;  // the current cover filling the middle
};

}  // namespace foc::layout
