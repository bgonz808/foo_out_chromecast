// The covers as a stack (core/video/layout/cover_stack.h): askew alternates, scatter is a release's
// own and bounded, the cases turn toward their spines as they overlap.
#include <cmath>
#include <cstdint>

#include "core/video/layout/case_motion.h"
#include "core/video/layout/cover_stack.h"
#include "testing.h"

namespace {

using foc::video::layout::kRadiansPerDegree;
using foc::video::layout::kScatterAcross;
using foc::video::layout::kScatterDown;
using foc::video::layout::kScatterRoll;
using foc::video::layout::stack_look;
using foc::video::layout::stack_motion;
using foc::video::layout::stack_pose;
using foc::video::layout::stack_turn;
using foc::video::layout::StackLook;
using foc::video::layout::StackPose;

FOC_TEST(stack_still_by_default) {
  const StackLook look = stack_look(0, 0, 0, 0);
  for (std::uint32_t slot = 0; slot < 12; ++slot) {
    const StackPose pose = stack_pose(look, slot, 3, 0x1234U + slot);
    FOC_CHECK(std::fabs(pose.across) < 1e-9F && std::fabs(pose.down) < 1e-9F && std::fabs(pose.roll) < 1e-9F);
  }
  FOC_CHECK(std::fabs(stack_turn(20.0F * kRadiansPerDegree, 0.0F) - (20.0F * kRadiansPerDegree)) < 1e-6F);
}

FOC_TEST(stack_askew_alternates_each_way) {
  const StackLook look = stack_look(0, 0, 6, 0);
  const float six = 6.0F * kRadiansPerDegree;
  // Two rows: down a column, and across a row, the sense changes.
  FOC_CHECK(std::fabs(stack_pose(look, 0, 2, 0).roll - six) < 1e-6F);
  FOC_CHECK(std::fabs(stack_pose(look, 1, 2, 0).roll + six) < 1e-6F);
  FOC_CHECK(std::fabs(stack_pose(look, 2, 2, 0).roll + six) < 1e-6F);
  FOC_CHECK(std::fabs(stack_pose(look, 3, 2, 0).roll - six) < 1e-6F);
  // Over the most: the most.
  FOC_CHECK(std::fabs(stack_look(0, 0, 400, 0).askew - (15.0F * kRadiansPerDegree)) < 1e-6F);
}

FOC_TEST(stack_scatter_is_a_releases_own_and_bounded) {
  const StackLook look = stack_look(0, 100, 0, 0);
  // The same release, any slot: the same pose (it keeps it as it moves along).
  const StackPose here = stack_pose(look, 0, 2, 0xABCDEFULL);
  const StackPose there = stack_pose(look, 5, 2, 0xABCDEFULL);
  FOC_CHECK(std::fabs(here.across - there.across) < 1e-9F && std::fabs(here.down - there.down) < 1e-9F &&
            std::fabs(here.roll - there.roll) < 1e-9F);
  // Releases differ, within the bounds.
  bool differ = false;
  for (std::uint64_t key = 1; key < 200; ++key) {
    const StackPose pose = stack_pose(look, 0, 1, key * 7919U);
    FOC_CHECK(std::fabs(pose.across) <= kScatterAcross && std::fabs(pose.down) <= kScatterDown &&
              std::fabs(pose.roll) <= kScatterRoll);
    differ = differ || std::fabs(pose.across - here.across) > 0.01F;
  }
  FOC_CHECK(differ);
  // Half the scatter: within half the bounds.
  const StackPose half = stack_pose(stack_look(0, 50, 0, 0), 0, 2, 0xABCDEFULL);
  FOC_CHECK(std::fabs(half.across - (here.across / 2.0F)) < 1e-5F);
}

FOC_TEST(stack_cases_turn_toward_their_spines_as_they_overlap) {
  const float tilt = 20.0F * kRadiansPerDegree;
  float before = stack_turn(tilt, 0.0F);
  for (const float overlap : {0.2F, 0.45F, 0.7F, 0.9F}) {
    const float turn = stack_turn(tilt, overlap);
    FOC_CHECK(turn > before);
    before = turn;
  }
  FOC_CHECK(before > 85.0F * kRadiansPerDegree && before < 90.0F * kRadiansPerDegree);
  // The other way for the other side.
  FOC_CHECK(std::fabs(stack_turn(-tilt, 0.9F) + before) < 1e-6F);
}

FOC_TEST(stack_motion_settles_as_it_closes) {
  // All of the motion not overlapped; none at the most (a shelf's spines stand still); less as it closes.
  FOC_CHECK(stack_motion(0.0F) == 1.0F);
  FOC_CHECK(std::fabs(stack_motion(0.9F)) < 1e-6F);
  float before = 1.0F;
  for (int percent = 5; percent <= 90; percent += 5) {
    const float now = stack_motion(static_cast<float>(percent) / 100.0F);
    FOC_CHECK(now < before && now >= 0.0F);
    before = now;
  }
}

}  // namespace
