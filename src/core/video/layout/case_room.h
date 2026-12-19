// How far each of layout C's jewel cases may move (a share of its motion's reach, 0 - 1) without ever
// meeting a neighbor. Each case is seen by a camera of its own (case_view.h); here, as the shadows
// reckon with a neighbor (neighbor_box), the cases stand in one plane, their middles where the picture
// shows them, measured in its pixels. A pair's largest share both may take is found by halving: at
// each share tried, every corner of the two cases' ranges of pose (and of their scatter's, of place
// and roll) against every other, two boxes apart when an axis separates them. Each case takes the
// least of its pairs' shares, so that no timing of their motions can bring two into contact. Pure,
// unit tested.
#pragma once

#include <span>

#include "core/video/layout/case_motion.h"
#include "core/video/layout/jewel_case.h"

namespace foc::video::layout {

struct RoomCase {
  float centre_x = 0.0F;  // its middle in the picture (pixels)
  float centre_y = 0.0F;
  float scale = 1.0F;  // pixels a millimetre
  Vec3 size;           // millimetres: the largest case the place may hold (case_size)
  CasePose rest;
  CasePose reach;  // its motion's, each way (case_motion.h)
  // Scatter (cover_stack.h): how far its middle may lie from the centre (pixels) and its roll from
  // rest's (radians), each way.
  float loose_x = 0.0F;
  float loose_y = 0.0F;
  float loose_roll = 0.0F;
};

// The clearance kept between two cases (pixels).
inline constexpr float kRoomClearance = 1.0F;
// A share less than this is none: motion of a pixel or so is a shimmer, not a motion.
inline constexpr float kLeastRoom = 0.05F;

// Each case's share of its reach, written to `shares` (as many as there are cases).
void motion_room(std::span<const RoomCase> cases, std::span<float> shares) noexcept;

// Whether two cases, posed so (each at its centre), lie apart by at least `clearance` pixels.
[[nodiscard]] bool cases_apart(const RoomCase& one, const CasePose& one_pose, const RoomCase& other,
                               const CasePose& other_pose, float clearance) noexcept;

}  // namespace foc::video::layout
