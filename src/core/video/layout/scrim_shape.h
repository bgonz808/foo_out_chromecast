// One scrim behind a block of layout C's text: the lines' boxes - each as wide as its text, stacked
// top to bottom - outlined as a single shape whose corners are rounded both ways (outward where a
// box ends, inward where a narrower one meets a wider), instead of a box per line that steps from
// one to the next. Pure, unit tested; layout_c.cpp turns the corners into a Direct2D path.
#pragma once

#include <cstddef>
#include <span>

#include "core/video/layout/band_grid.h"

namespace foc::video::layout {

// A corner of the outline: where its two sides meet, the radius it is rounded by there (no more
// than half of either side) and which way it turns.
struct ScrimCorner {
  float x = 0.0F;
  float y = 0.0F;
  float radius = 0.0F;
  bool outward = true;  // a convex corner (clockwise on the screen); else an inward one
};

// Two corners a row, each side.
inline constexpr std::size_t kMostScrimRows = 8;
inline constexpr std::size_t kMostScrimCorners = 4 * kMostScrimRows;

// The outline of `rows` (top to bottom; a gap between two is closed, the lower one reaching up to
// the one above) into `out`, clockwise on the screen from the top left; how many corners. Rows past
// kMostScrimRows, and empty ones, are left out.
std::size_t scrim_outline(std::span<const Box> rows, float radius, std::span<ScrimCorner> out) noexcept;

}  // namespace foc::video::layout
