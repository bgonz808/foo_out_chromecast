// A picture as the graphics side has it (32-bit pixels: blue, green, red, unused)
// into the form video encoders take ("NV12": a full-size plane of brightness, then a
// half-size plane of colour, one pair of values for each 2x2 block of pixels).
//
// The colour arithmetic is the HD television standard's (BT.709) with its "limited"
// range - brightness 16..235, colour 16..240 - which is what a television expects
// from a video stream that does not say otherwise.
//
// This is the plain, in-memory way. The graphics card can do the same without the
// picture leaving it; that path replaces this one where it is available.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace foc::video {

// The bytes an NV12 picture of this size takes. Width and height must be even.
[[nodiscard]] constexpr std::size_t nv12_bytes(std::uint32_t width, std::uint32_t height) noexcept {
  return (static_cast<std::size_t>(width) * height * 3) / 2;
}

// Converts `width` x `height` pixels (rows top to bottom) into `out`, which must hold
// nv12_bytes(width, height). Does nothing if the sizes do not fit or are odd.
void bgra_to_nv12(std::span<const std::uint32_t> pixels, std::uint32_t width, std::uint32_t height,
                  std::span<std::byte> out) noexcept;

}  // namespace foc::video
