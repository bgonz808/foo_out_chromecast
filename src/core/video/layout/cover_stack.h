// The covers beside the current one as a stack (layout C): each slot's own pose - turned in the
// picture's plane one way then the other (askew), lying loosely (scatter: moved and turned a little,
// as its release's own, so that a cover keeps its pose as it moves along), and how far the jewel
// cases turn as they overlap (their spines side by side at the most, as on a shelf). Pure, unit
// tested.
#pragma once

#include <cstdint>

#include "core/video/layout/jewel_case.h"

namespace foc::video::layout {

struct StackLook {
  float scatter = 0.0F;      // 0 - 1
  float askew = 0.0F;        // radians
  float perspective = 0.0F;  // radians (flat covers)
  float overlap = 0.0F;      // 0 - 1 (band_grid.h's, as a share)
};
// From the settings: percents and degrees (band_grid.h's ranges).
[[nodiscard]] StackLook stack_look(std::uint32_t overlap, std::uint32_t scatter, std::uint32_t askew,
                                   std::uint32_t perspective) noexcept;

// The most a scattered cover moves (of a cell, each way) and turns (radians).
inline constexpr float kScatterAcross = 0.10F;
inline constexpr float kScatterDown = 0.06F;
inline constexpr float kScatterRoll = 0.14F;  // about 8 degrees

struct StackPose {
  float across = 0.0F;  // moved, in cells
  float down = 0.0F;
  float roll = 0.0F;  // turned in the picture's plane (radians; +: clockwise on the screen, y down)
};
// Slot `slot` of a side's grid (column-major, `rows` a column), its release's `key` (0: none, the slot's
// own pose).
[[nodiscard]] StackPose stack_pose(const StackLook& look, std::uint32_t slot, std::uint32_t rows,
                                   std::uint64_t key) noexcept;

// How far a jewel case turns at rest (radians, the tilt's sense) as the stack overlaps: the tilt
// overlapped not at all; more as it overlaps more, nearly edge-on at the most - its spine showing,
// beside the next's.
[[nodiscard]] float stack_turn(float tilt, float overlap) noexcept;
// How much of its motion (case_motion.h) a case in the stack keeps as the stack overlaps: all of it
// overlapped not at all, none at the most - spines side by side, as on a shelf, stand still - along
// the curve the turn takes (stack_turn).
[[nodiscard]] float stack_motion(float overlap) noexcept;

}  // namespace foc::video::layout
