// The parts of a picture to draw again, as few boxes as will do (case_style.cpp's still band lit by the
// visualizer: the cases' parts, not the gaps and text between them): boxes joined where they overlap or lie
// within `gap` of each other; then, while more than `most` are left, the two whose joined box adds the
// least area, and again any that box comes near. What is left never overlaps. Pure, unit tested.
#pragma once

#include <cstddef>
#include <span>

#include "core/video/layout/band_grid.h"

namespace foc::video::layout {

// Joins `boxes` in place (empty ones dropped); returns how many are left, at its front.
[[nodiscard]] std::size_t join_boxes(std::span<Box> boxes, float gap, std::size_t most) noexcept;

}  // namespace foc::video::layout
