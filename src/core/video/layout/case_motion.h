// How layout C's jewel cases sit and move (the 3D style). At rest each is turned a little so that a
// spine shows - the releases played before and the current one their hinge side's, those to come
// their opening side's - and with Liveliness on each turns gently on all three axes: slow sines, a
// phase of its own per slot, never further from rest than the setting's reach. Pure, unit tested.
#pragma once

#include <cmath>
#include <cstdint>
#include <numbers>

namespace foc::video::layout {

enum class Liveliness : std::uint8_t { Off, Subtle, Lively };

// A case's turn, in radians: about its upright axis (turn: + brings the hinge side forward), its
// sideways axis (tip: + takes its top away) and the view's axis (roll: + clockwise on the screen).
struct CasePose {
  float turn = 0.0F;
  float tip = 0.0F;
  float roll = 0.0F;
};

inline constexpr float kRadiansPerDegree = std::numbers::pi_v<float> / 180.0F;

// The most a case moves away from rest, each way, at each liveliness.
[[nodiscard]] constexpr CasePose motion_reach(Liveliness liveliness) noexcept {
  constexpr CasePose kSubtle{
      .turn = 3.0F * kRadiansPerDegree, .tip = 1.5F * kRadiansPerDegree, .roll = 0.8F * kRadiansPerDegree};
  constexpr CasePose kLively{
      .turn = 8.0F * kRadiansPerDegree, .tip = 4.0F * kRadiansPerDegree, .roll = 2.0F * kRadiansPerDegree};
  switch (liveliness) {
    case Liveliness::Off:
      return CasePose{};
    case Liveliness::Subtle:
      return kSubtle;
    case Liveliness::Lively:
      return kLively;
  }
  return CasePose{};
}

// At rest: turned by `tilt` (radians) to show the hinge side's spine, or the opening side's; seen
// a little from above, so that the top edge and its ribs show (the camera, level with the case's
// middle, sees neither edge until the case leans back past its top's own angle, ~6 degrees).
inline constexpr float kRestTip = -8.5F * kRadiansPerDegree;

[[nodiscard]] constexpr CasePose rest_pose(float tilt, bool opening_side) noexcept {
  return CasePose{.turn = opening_side ? -tilt : tilt, .tip = kRestTip, .roll = 0.0F};
}

// A reach, `share` (0 - 1) of it.
[[nodiscard]] constexpr CasePose share_of(const CasePose& reach, float share) noexcept {
  return CasePose{.turn = reach.turn * share, .tip = reach.tip * share, .roll = reach.roll * share};
}

// The pose of the case with phase number `phase` (a slot's own) `seconds` into the picture: `rest`
// plus each axis' slow sine, scaled to `share` (0 - 1: the room it has, case_room.h) of the
// liveliness' reach. Lively moves a little faster too.
[[nodiscard]] inline CasePose case_pose(const CasePose& rest, Liveliness liveliness, float share,
                                        std::uint32_t phase, double seconds) noexcept {
  if (liveliness == Liveliness::Off || !(share > 0.0F)) {
    return rest;
  }
  constexpr double kTwoPi = 2.0 * std::numbers::pi;
  // Each axis' period (seconds): unlike one another, so that the motion never quite repeats.
  constexpr double kTurnPeriod = 9.7;
  constexpr double kTipPeriod = 7.3;
  constexpr double kRollPeriod = 12.1;
  constexpr double kLivelyPace = 1.4;
  // Slot after slot a golden angle on: neighbours never in step.
  constexpr double kGoldenAngle = 2.399963229728653;
  constexpr double kTipOffset = 1.1;
  constexpr double kRollOffset = 2.3;
  const double pace = liveliness == Liveliness::Lively ? kLivelyPace : 1.0;
  const double own = kGoldenAngle * static_cast<double>(phase);
  const double at = seconds * pace * kTwoPi;
  const CasePose reach = share_of(motion_reach(liveliness), share);
  return CasePose{
      .turn = rest.turn + (reach.turn * static_cast<float>(std::sin((at / kTurnPeriod) + own))),
      .tip = rest.tip + (reach.tip * static_cast<float>(std::sin((at / kTipPeriod) + own + kTipOffset))),
      .roll =
          rest.roll + (reach.roll * static_cast<float>(std::sin((at / kRollPeriod) + own + kRollOffset)))};
}

}  // namespace foc::video::layout
