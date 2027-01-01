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
#include <vector>

#include "component/video/layout/cover_style.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/cover_stack.h"
#include "core/video/layout/fill_mask.h"

namespace foc::layout {

class FlatStyle final : public CoverStyle {
 public:
  explicit FlatStyle(const CoverLay& lay) noexcept
      : lay_(lay), stack_(video::layout::stack_look(lay.overlap, lay.scatter, lay.askew, lay.perspective)) {}
  void forget_target() noexcept override;
  void set_current(ID2D1DeviceContext& target, const CoverPixels& cover) override;
  void keep(ID2D1DeviceContext& target, std::uint64_t key, const CoverPixels& cover,
            const std::shared_ptr<const video::layout::ReleaseText>& text) override;
  void retune(ID2D1DeviceContext& target, const CaseLook& look, const video::layout::BandGeometry& geometry,
              float scale, bool fill, const CoverLay& lay) override;
  // The covers' lay changed in place (the 3D style's own flat covers, too).
  void relay(const CoverLay& lay) noexcept;
  void draw(ID2D1DeviceContext& target, const video::layout::BandGeometry& geometry, bool fill,
            std::span<const std::uint64_t> history, std::span<const std::uint64_t> next,
            double seconds) override;
  void let_go_unused(Clock::time_point before) noexcept override;
  void set_ground_share(float share) noexcept override { ground_share_ = share; }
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
  // One release's cover in its slot (its `at` of a side's grid, `rows` a column), dimmed by `dim` (0-1
  // of black over it), posed as the stack says; `inward`: +1 the middle to its right, -1 to its left.
  void slot(ID2D1DeviceContext& target, const video::layout::BandGeometry& geometry, std::size_t at,
            bool history, std::uint64_t key, float dim);
  // Small bitmaps drawn stretched (so that they take any transform the covers do): a soft shadow, black,
  // the color of a release with no cover. Made once per target.
  [[nodiscard]] bool plain_bitmaps(ID2D1DeviceContext& target);
  void shadow(ID2D1DeviceContext& target, const video::layout::Box& box, float reach, float corner);
  float ground_share_ = 1.0F;  // the shadows' strength (set_ground_share)
  static void picture(ID2D1DeviceContext& target, const video::layout::Box& box, ID2D1Bitmap& bitmap);

  // The Fill cover: its edge's mask (and with Frost, the sharp art's deeper one), made once per size;
  // its art blurred, made once per cover. False where one could not be made.
  [[nodiscard]] bool fill_masks(ID2D1DeviceContext& target, D2D1_SIZE_U size, float scale);
  [[nodiscard]] Microsoft::WRL::ComPtr<ID2D1Bitmap> make_mask(ID2D1DeviceContext& target, D2D1_SIZE_U size,
                                                              const video::layout::FillMask& mask);
  [[nodiscard]] bool frost(ID2D1DeviceContext& target, float sigma);
  void draw_fill(ID2D1DeviceContext& target, const video::layout::Box& cover);

  CoverLay lay_;
  video::layout::StackLook stack_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap> soft_shadow_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap> black_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap> placeholder_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap> fill_mask_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap> sharp_mask_;  // with Frost: the sharp art's, deeper in
  D2D1_SIZE_U mask_size_{};
  std::vector<std::uint8_t> mask_pixels_;         // (its room kept: masks of one size are made again)
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> frosted_;  // the current cover blurred (Frost)
  Microsoft::WRL::ComPtr<ID2D1BitmapBrush> frosted_brush_;
  float frosted_sigma_ = 0.0F;

  std::array<Kept, kKept> kept_;
  Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap> current_;
  Microsoft::WRL::ComPtr<ID2D1BitmapBrush> current_brush_;  // the current cover filling the middle
};

}  // namespace foc::layout
