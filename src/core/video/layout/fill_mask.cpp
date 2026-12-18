#include "core/video/layout/fill_mask.h"

#include <algorithm>
#include <cmath>

namespace foc::video::layout {
namespace {

constexpr float kFadeReach = 0.65F;  // the fade's ramp: across this share of the width

// Smoothstep: 3x^2 - 2x^3, flat at both ends.
float smooth(float share) noexcept {
  constexpr float kSquares = 3.0F;
  constexpr float kCubes = 2.0F;
  return share * share * (kSquares - (kCubes * share));
}

}  // namespace

float fill_alpha(float across, float down, float width, float height, const FillMask& mask) noexcept {
  if (!(width > 0.0F) || !(height > 0.0F)) {
    return 0.0F;
  }
  // How far outside the rounded box the pixel's middle is (less than 0 inside: a rounded box's
  // distance).
  const float half_width = width / 2.0F;
  const float half_height = height / 2.0F;
  const float round = std::clamp(mask.round, 0.0F, std::min(half_width, half_height));
  const float side = std::fabs(across - half_width) - (half_width - round);
  const float end = std::fabs(down - half_height) - (half_height - round);
  const float outside =
      std::hypot(std::max(side, 0.0F), std::max(end, 0.0F)) + std::min(std::max(side, end), 0.0F) - round;
  // Hard: a pixel's width of smoothing; feathered: full opacity `feather` in.
  const float feather = std::max(mask.feather, 1.0F);
  constexpr float kHalfPixel = 0.5F;  // (hard: the edge through the pixels' middles)
  float alpha =
      smooth(std::clamp((-outside + (mask.feather > 0.0F ? 0.0F : kHalfPixel)) / feather, 0.0F, 1.0F));
  if (mask.fade) {
    const float least = std::clamp(mask.fade_least, 0.0F, 1.0F);
    alpha *= least + ((1.0F - least) * smooth(std::clamp(across / (kFadeReach * width), 0.0F, 1.0F)));
  }
  return alpha;
}

}  // namespace foc::video::layout
