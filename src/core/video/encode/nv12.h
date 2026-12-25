// A picture as the graphics side has it (32-bit pixels: blue, green, red, unused)
// into the form video encoders take ("NV12": a full-size plane of brightness, then a
// half-size plane of colour, one pair of values for each 2x2 block of pixels).
//
// The colour arithmetic is the HD television standard's (BT.709) with its "limited"
// range - brightness 16..235, colour 16..240 - which is what a television expects
// from a video stream that does not say otherwise.
//
// This is the in-memory way: AVX2 where the processor has it (16 pixels at a time),
// else SSE4.1 (8 at a time), else plain arithmetic - all with identical results. The graphics card can do the
// same without the picture leaving it; that path replaces this one where it is
// available.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "core/video/codec.h"

namespace foc::video {

// The bytes an NV12 picture of this size takes. Width and height must be even.
[[nodiscard]] constexpr std::size_t nv12_bytes(std::uint32_t width, std::uint32_t height) noexcept {
  return (static_cast<std::size_t>(width) * height * 3) / 2;
}

// The same at `depth`: P010 (10 bits) takes two bytes a sample, twice NV12's.
[[nodiscard]] constexpr std::size_t picture_bytes(Depth depth, std::uint32_t width,
                                                  std::uint32_t height) noexcept {
  return nv12_bytes(width, height) * (depth == Depth::Ten ? 2U : 1U);
}

// A black picture in the encoder's form at `depth`, into `out` (resized to it): NV12's
// brightness 16 and no colour 128, or P010's 64 and 512 as it holds them (x 64, each a
// 16-bit word, low byte first).
void black_picture(Depth depth, std::uint32_t width, std::uint32_t height, std::vector<std::byte>& out);

// Converts `width` x `height` pixels (rows top to bottom) into `out`, which must hold
// nv12_bytes(width, height). Does nothing if the sizes do not fit or are odd.
void bgra_to_nv12(std::span<const std::uint32_t> pixels, std::uint32_t width, std::uint32_t height,
                  std::span<std::byte> out) noexcept;

// Which version does the work. Asking for one the processor does not have gives the
// best one below it.
enum class Nv12Path : std::uint8_t { Plain, Sse41, Avx2 };

// The same with a version chosen (for tests and measurements).
void bgra_to_nv12_with(Nv12Path path, std::span<const std::uint32_t> pixels, std::uint32_t width,
                       std::uint32_t height, std::span<std::byte> out) noexcept;

// The version bgra_to_nv12 uses on this processor.
[[nodiscard]] Nv12Path nv12_best_path() noexcept;

// The plain version, whatever the processor: what the others are checked against.
inline void bgra_to_nv12_plain(std::span<const std::uint32_t> pixels, std::uint32_t width,
                               std::uint32_t height, std::span<std::byte> out) noexcept {
  bgra_to_nv12_with(Nv12Path::Plain, pixels, width, height, out);
}

}  // namespace foc::video
