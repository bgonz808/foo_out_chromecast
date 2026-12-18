// The accent a cover suggests (layout C's seek bar and badge outlines, when chosen): its most present
// vivid hue - each pixel weighed by how colorful it is, grays not at all - made light and colorful
// enough to be seen against the picture's dark parts. None for a cover of grays, or one with too
// little color to speak of. Found once per cover, on the thread that decodes it. Pure, unit tested.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace foc::video::layout {

// Where layout C's accent comes from: the current cover (else foobar2000's), or foobar2000's
// Default UI colors.
enum class AccentFrom : std::uint8_t { Art, Theme };

struct ArtAccent {
  std::uint32_t rgb = 0;  // 0xRRGGBB
  bool known = false;
};

// From a cover's 32-bit pixels, blue first (opaque), `stride` bytes a row.
[[nodiscard]] ArtAccent art_accent(std::span<const std::byte> pixels, std::uint32_t width,
                                   std::uint32_t height, std::uint32_t stride) noexcept;

}  // namespace foc::video::layout
