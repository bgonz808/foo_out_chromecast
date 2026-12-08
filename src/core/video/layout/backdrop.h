// The band's ground (layout C): the current cover shrunk to a few dozen pixels a side, blurred
// and darkened. Drawn stretched across the band (smoothly interpolated) it is the cover's colors
// as a soft wash behind everything. Made once per cover, on the thread that decodes it; 9 KB.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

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

}  // namespace foc::video::layout
