// The band's ground (layout C): the current cover shrunk to a few dozen pixels a side, blurred
// and darkened. Drawn stretched across the band (smoothly interpolated) it is the cover's colors
// as a soft wash behind everything. Made once per cover, on the thread that decodes it; 9 KB.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/contrast.h"

namespace foc::video::layout {

struct Backdrop {
  static constexpr std::uint32_t kSide = 48;
  static constexpr double kKept = 0.30;  // of the cover's light (its sRGB values)
  // 32-bit pixels, blue in the low byte, opaque; kSide rows of kSide.
  std::array<std::uint32_t, static_cast<std::size_t>(kSide) * kSide> pixels{};
  BrightGrid bright;  // of the pixels above
  bool known = false;
};

// From a cover's 32-bit pixels, blue first (opaque), `stride` bytes a row.
void make_backdrop(std::span<const std::byte> pixels, std::uint32_t width, std::uint32_t height,
                   std::uint32_t stride, Backdrop& out) noexcept;

// The light the backdrop sends the cases (layout C's 3D style) from above and from below: the
// average color, in linear light, of the upper and the lower half of the part of it the band shows
// (`crop`, shares of its side) - each as a tint, its brightness taken out (divided by its channels'
// mean) and `strength` of the way from white to that (the cases keep their light; it takes the
// backdrop's hue). White without a backdrop.
struct Surround {
  std::array<float, 3> above{1.0F, 1.0F, 1.0F};  // red, green, blue
  std::array<float, 3> below{1.0F, 1.0F, 1.0F};
  friend bool operator==(const Surround&, const Surround&) = default;
};
inline constexpr float kSurroundStrength = 0.4F;
[[nodiscard]] Surround surround_of(const Backdrop& backdrop, const Box& crop,
                                   float strength = kSurroundStrength) noexcept;

}  // namespace foc::video::layout
