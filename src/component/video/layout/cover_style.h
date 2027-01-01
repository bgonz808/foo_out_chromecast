// How layout C draws its covers - the current one, and one per release in the band's grids.
// Everything else is layout C's own and the same in every style (layout_c.h): the places
// (core/video/layout/band_grid.h), the band's backdrop under the covers, and the text, its
// scrims and badges over them. A style draws only the covers, between the two.
//
// The flat covers of the 2D style are Direct2D's (flat_style.h). The 3D style's jewel cases
// (case_style.h) are drawn with Direct3D 11 on the encoder's device into the same target texture:
// the style flushes Direct2D (`target.Flush()`), draws the cases into the texture's band with its
// own pipeline, and returns; Direct2D then draws the text over them. Nothing about the band's
// geometry, the releases or the text changes for that.
#pragma once

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <d3d11.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

#include "component/video/compose/layout_painter.h"
#include "component/video/layout/band_clock.h"
#include "component/video/layout/layout_choice.h"
#include "core/video/layout/backdrop.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/inlay.h"

namespace foc::layout {

// How the covers lie, either style: the Fill cover's edge (band_grid.h's fill_edge), and the covers
// beside as a stack (band_grid.h's ranges): how much each hides of the next, how loosely they lie
// (percent), turned in the picture's plane and away toward the current cover (degrees).
struct CoverLay {
  std::uint8_t fill_edge = video::layout::fill_edge::kRounded;
  std::uint16_t overlap = 0;
  std::uint16_t scatter = 0;
  std::uint8_t askew = 0;
  std::uint8_t perspective = 0;
};

// Where the visualizer's picture is, for the light the band takes from it: a view of the texture it
// lies in, its place there (0 to 1 across and down: left, top, right, bottom) and on the card
// (pixels). No view: nothing lights the band.
struct VisualLight {
  ID3D11ShaderResourceView* view = nullptr;
  std::array<float, 4> within{};
  video::layout::Box place;
};

class CoverStyle {
 public:
  using Clock = std::chrono::steady_clock;

  CoverStyle() = default;
  virtual ~CoverStyle() = default;
  CoverStyle(const CoverStyle&) = delete;
  CoverStyle& operator=(const CoverStyle&) = delete;
  CoverStyle(CoverStyle&&) = delete;
  CoverStyle& operator=(CoverStyle&&) = delete;

  // Everything made on a target is let go: a new target follows.
  virtual void forget_target() noexcept = 0;
  // The current cover from now on (empty pixels: none), made on `target`'s device.
  virtual void set_current(ID2D1DeviceContext& target, const CoverPixels& cover) = 0;
  // The current release's text (a jewel case's inlay; the flat style has no use for it). Outside
  // the target's BeginDraw.
  virtual void set_current_text(ID2D1DeviceContext& target, const video::layout::ReleaseText& text) {
    static_cast<void>(target);
    static_cast<void>(text);
  }
  // A release's cover (and its text, if known), kept under `key` (its bytes' hash) for drawing in
  // a slot: made on `target`'s device once - a key kept already costs nothing, unless its cover comes
  // at another size or its text is other. Outside BeginDraw.
  virtual void keep(ID2D1DeviceContext& target, std::uint64_t key, const CoverPixels& cover,
                    const std::shared_ptr<const video::layout::ReleaseText>& text) = 0;
  // The layout changed in place (layout_scope.h): the cases' look, the places, the covers' lay. The
  // covers kept stay; what was made from what changed is made again. Outside BeginDraw.
  virtual void retune(ID2D1DeviceContext& target, const CaseLook& look,
                      const video::layout::BandGeometry& geometry, float scale, bool fill,
                      const CoverLay& lay) = 0;
  // Draws the covers (inside the target's BeginDraw, canvas units): the current one in
  // `geometry.cover` (filling it, cut to its shape, when it is the whole middle), and a release
  // per slot - `history` and `next` hold each slot's key, nearest first (0: a release with no
  // cover). The slots past the spans' ends are empty. `seconds`: the picture's own time (motion).
  virtual void draw(ID2D1DeviceContext& target, const video::layout::BandGeometry& geometry, bool fill,
                    std::span<const std::uint64_t> history, std::span<const std::uint64_t> next,
                    double seconds) = 0;
  // Covers not in the slots drawn last since `before` are let go (nothing is held forever).
  virtual void let_go_unused(Clock::time_point before) noexcept = 0;
  // The covers look different from one frame to the next (they move): the band is drawn again for
  // every picture.
  [[nodiscard]] virtual bool moving() const noexcept { return false; }
  // Something moving (a case, its shadow) may reach into `pixels` (the picture's): what lies there
  // changes from one picture to the next.
  [[nodiscard]] virtual bool moving_over(const video::layout::Box& pixels) const noexcept {
    static_cast<void>(pixels);
    return false;
  }
  // Where the covers drawn last lie, in the canvas's units: past the band's box where one seen tilted
  // overhangs it (empty: none drawn).
  [[nodiscard]] virtual video::layout::Box reach() const noexcept { return {}; }
  // The band's steps timed on the card: the style marks those it draws there itself.
  virtual void set_clock(BandClock* clock) noexcept { static_cast<void>(clock); }
  // Its shadows drawn at one pixel to `scale` of the picture's each way (1, 2 or 4), if it draws them
  // so.
  virtual void set_shadow_scale(std::uint32_t scale) noexcept { static_cast<void>(scale); }
  // How much of the ground its shadows fall on is there (0-1: the whole picture's visualizer shows through
  // the rest - band_grid.h's VisualPlace): the shadows as strong, none on none.
  virtual void set_ground_share(float share) noexcept { static_cast<void>(share); }
  // The finest such scale worth drawing its shadows at (shadow_scale.h's finest_for).
  [[nodiscard]] virtual std::uint32_t finest_shadow_scale() const noexcept { return 1; }
  // The light the band's backdrop sends from above and below (backdrop.h surround_of), if it lights
  // what it draws.
  virtual void set_surround(const video::layout::Surround& surround) noexcept { static_cast<void>(surround); }
  // The visualizer's picture now, lighting what it draws, if it is lit so.
  virtual void set_visual_light(const VisualLight& light) noexcept { static_cast<void>(light); }
  // Whether each new picture of the visualizer's changes what it draws (it is drawn again with it).
  [[nodiscard]] virtual bool lit_by_visual() const noexcept { return false; }
  // The parts of the band a style drew again (relight), canvas units: apart from each other.
  struct Relit {
    static constexpr std::size_t kMost = 4;
    std::array<video::layout::Box, kMost> parts{};
    std::size_t count = 0;
  };
  // Draws the band again for a new picture of the visualizer's alone (inside the target's BeginDraw,
  // in place of the backdrop and draw), from what it kept when it drew it last - if it can: the parts
  // of the band drawn again (what was drawn over the covers there - the text - is to be drawn again in
  // them, and nothing outside them), or none (nothing drawn) when it kept nothing, or the band or the
  // target is not the same.
  [[nodiscard]] virtual std::optional<Relit> relight(ID2D1DeviceContext& target,
                                                     const video::layout::BandGeometry& geometry, bool fill) {
    static_cast<void>(target);
    static_cast<void>(geometry);
    static_cast<void>(fill);
    return std::nullopt;
  }
};

}  // namespace foc::layout
