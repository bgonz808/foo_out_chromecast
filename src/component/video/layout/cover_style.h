// How layout C draws its covers - the current one, and one per release in the band's grids.
// Everything else is layout C's own and the same in every style (layout_c.h): the places
// (core/video/layout/band_grid.h), the band's backdrop under the covers, and the text, its
// scrims and badges over them. A style draws only the covers, between the two.
//
// Phase 1: flat covers with Direct2D (flat_style.h). Phase 2 (docs/video-backlog.md, "Layout
// C's 3D style"): jewel cases with Direct3D 11 on the encoder's device - the same device and the
// same target texture: the style flushes Direct2D (`target.Flush()`), draws the cases into the
// texture's band with its own pipeline, and returns; Direct2D then draws the text over them.
// Nothing about the band's geometry, the releases or the text changes for that.
#pragma once

#include <SDK/foobar2000.h>

#include <d2d1_1.h>

#include <chrono>
#include <cstdint>
#include <span>

#include "component/video/compose/layout_painter.h"
#include "core/video/layout/band_grid.h"

namespace foc::layout {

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
  // A release's cover, kept under `key` (its bytes' hash) for drawing in a slot: made on
  // `target`'s device once - a key kept already costs nothing.
  virtual void keep(ID2D1DeviceContext& target, std::uint64_t key, const CoverPixels& cover) = 0;
  // Draws the covers (inside the target's BeginDraw, canvas units): the current one in
  // `geometry.cover` (filling it, cut to its shape, when it is the whole middle), and a release
  // per slot - `history` and `next` hold each slot's key, nearest first (0: a release with no
  // cover). The slots past the spans' ends are empty.
  virtual void draw(ID2D1DeviceContext& target, const video::layout::BandGeometry& geometry, bool fill,
                    std::span<const std::uint64_t> history, std::span<const std::uint64_t> next) = 0;
  // Covers not in the slots drawn last since `before` are let go (nothing is held forever).
  virtual void let_go_unused(Clock::time_point before) noexcept = 0;
};

}  // namespace foc::layout
