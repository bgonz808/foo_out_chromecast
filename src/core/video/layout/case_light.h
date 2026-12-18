// How a jewel case's surfaces take the light (layout C's 3D style): the processor's twin of what
// the pixel shader does (component/video/layout/case_shaders.hlsl), so that its arithmetic is
// tested here. The top and bottom edges' ribs are a sawtooth of ridges - up the first half of each
// pitch, down the second - bent into the edge's normal, no triangles and no texture; ribs finer
// than a few pixels fade out (they would only shimmer). The plastic's gloss rises toward grazing
// angles (Schlick's Fresnel term; no refraction). Pure, unit tested.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "core/video/layout/case_motion.h"
#include "core/video/layout/jewel_case.h"

namespace foc::video::layout {

// Ribs at fewer pixels a pitch than this show nothing; they come in fully over the next kRibFade.
inline constexpr float kRibLeast = 2.0F;
inline constexpr float kRibFade = 4.0F;
// The cases' plastic is polystyrene: refractive index about 1.59.
inline constexpr float kPolystyrene = 1.59F;
// The share of light a surface of refractive index `index` reflects seen straight on (Schlick's F0).
[[nodiscard]] constexpr float straight_on(float index) noexcept {
  const float ratio = (index - 1.0F) / (index + 1.0F);
  return ratio * ratio;
}
// The plastic's (about 0.052).
inline constexpr float kStraightOn = straight_on(kPolystyrene);

// Toward the light, in the view (x right, y down, z away from the camera): in front of the cases,
// above them and a little left. Not of unit length: made so where it is used.
inline constexpr Vec3 kTowardLight{.x = -0.2F, .y = -0.45F, .z = -0.87F};

// When the visualizer's colors light the cases: never, while they move (the band is drawn anew in
// every picture then anyway), or always - also when still, when that alone has the band drawn anew in
// every picture.
enum class VisualLight : std::uint8_t { Off, WithMotion, Always };

// Whether the visualizer lights the cases, chosen `light`, at `liveliness`.
[[nodiscard]] constexpr bool visual_lights(VisualLight light, Liveliness liveliness) noexcept {
  return light == VisualLight::Always || (light == VisualLight::WithMotion && liveliness != Liveliness::Off);
}

// The ribs' slope (height over distance) at `along` millimetres across the edge - `pitch` and
// `depth` the ribs', `footprint` the millimetres one pixel covers there.
[[nodiscard]] inline float rib_slope(float along, float pitch, float depth, float footprint) noexcept {
  constexpr float kTiny = 1e-4F;
  constexpr float kHalf = 0.5F;
  if (!(pitch > kTiny)) {
    return 0.0F;
  }
  const float fade = std::clamp(((pitch / std::max(footprint, kTiny)) - kRibLeast) / kRibFade, 0.0F, 1.0F);
  const float phase = (along / pitch) - std::floor(along / pitch);
  const float rising = phase < kHalf ? 1.0F : -1.0F;
  return fade * rising * depth / (pitch * kHalf);  // (up a depth in half a pitch)
}

// The ribbed edge's normal: `normal` (unit, outward) bent by the ribs' slope along `tangent` (unit,
// the direction `along` grows) - the normal of a surface raised by the ridges' height.
[[nodiscard]] inline Vec3 rib_normal(float along, float pitch, float depth, float footprint, Vec3 normal,
                                     Vec3 tangent) noexcept {
  const float slope = rib_slope(along, pitch, depth, footprint);
  const Vec3 bent{.x = normal.x - (slope * tangent.x),
                  .y = normal.y - (slope * tangent.y),
                  .z = normal.z - (slope * tangent.z)};
  const float length = std::sqrt((bent.x * bent.x) + (bent.y * bent.y) + (bent.z * bent.z));
  return Vec3{.x = bent.x / length, .y = bent.y / length, .z = bent.z / length};
}

// The share of light the plastic reflects, `facing` the cosine between its normal and the view
// (1: straight on, 0: grazing), scaled by `gloss` (0-1).
[[nodiscard]] inline float sheen(float facing, float gloss) noexcept {
  constexpr float kPower = 5.0F;
  const float away = 1.0F - std::clamp(facing, 0.0F, 1.0F);
  return gloss * (kStraightOn + ((1.0F - kStraightOn) * std::pow(away, kPower)));
}

}  // namespace foc::video::layout
