#include "core/video/layout/cover_stack.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/case_motion.h"

namespace foc::video::layout {
namespace {

constexpr float kPercent = 100.0F;
constexpr float kMostTurn = 1.53F;  // about 88 degrees: the spine, nearly face on

// A key's three numbers, each -1 to 1 (splitmix64: well spread from any key).
float spread(std::uint64_t key, unsigned which) noexcept {
  constexpr std::uint64_t kStep = 0x9E3779B97F4A7C15ULL;
  constexpr std::uint64_t kMixOne = 0xBF58476D1CE4E5B9ULL;
  constexpr std::uint64_t kMixTwo = 0x94D049BB133111EBULL;
  constexpr unsigned kShiftOne = 30;
  constexpr unsigned kShiftTwo = 27;
  constexpr unsigned kShiftThree = 31;
  constexpr unsigned kKept = 40;  // the top 24 bits: a float's
  constexpr auto kRange = static_cast<float>(1U << 24U);
  std::uint64_t mixed = key + (kStep * (which + 1U));
  mixed = (mixed ^ (mixed >> kShiftOne)) * kMixOne;
  mixed = (mixed ^ (mixed >> kShiftTwo)) * kMixTwo;
  mixed ^= mixed >> kShiftThree;
  return std::lerp(-1.0F, 1.0F, static_cast<float>(mixed >> kKept) / kRange);
}

}  // namespace

StackLook stack_look(std::uint32_t overlap, std::uint32_t scatter, std::uint32_t askew,
                     std::uint32_t perspective) noexcept {
  return StackLook{
      .scatter = static_cast<float>(std::min<std::uint32_t>(scatter, kMostScatter)) / kPercent,
      .askew = static_cast<float>(std::min<std::uint32_t>(askew, kMostAskew)) * kRadiansPerDegree,
      .perspective =
          static_cast<float>(std::min<std::uint32_t>(perspective, kMostPerspective)) * kRadiansPerDegree,
      .overlap = static_cast<float>(std::min<std::uint32_t>(overlap, kMostOverlap)) / kPercent};
}

StackPose stack_pose(const StackLook& look, std::uint32_t slot, std::uint32_t rows,
                     std::uint64_t key) noexcept {
  StackPose pose;
  // Askew: neighbors each way turned opposite ways (a checkerboard of column and row).
  const std::uint32_t column = slot / std::max(rows, 1U);
  const std::uint32_t row = slot % std::max(rows, 1U);
  pose.roll = ((column + row) % 2U == 0U ? 1.0F : -1.0F) * look.askew;
  if (look.scatter > 0.0F) {
    // (The slot's own where its release has no key.)
    const std::uint64_t own = key != 0 ? key : slot + 1U;
    pose.across = spread(own, 0) * look.scatter * kScatterAcross;
    pose.down = spread(own, 1) * look.scatter * kScatterDown;
    pose.roll += spread(own, 2) * look.scatter * kScatterRoll;
  }
  return pose;
}

namespace {

// The stack's overlap as a share of the most, 0 - 1.
float overlap_share(float overlap) noexcept {
  return std::clamp(overlap / (static_cast<float>(kMostOverlap) / kPercent), 0.0F, 1.0F);
}

}  // namespace

float stack_turn(float tilt, float overlap) noexcept {
  const float share = overlap_share(overlap);
  const float rest = std::min(std::fabs(tilt), kMostTurn);
  return std::copysign(rest + ((kMostTurn - rest) * share * share), tilt);  // (no tilt: +)
}

float stack_motion(float overlap) noexcept {
  const float share = overlap_share(overlap);
  return 1.0F - (share * share);
}

}  // namespace foc::video::layout
