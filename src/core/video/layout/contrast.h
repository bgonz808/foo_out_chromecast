// Text that reads on any cover (layout C): WCAG 2's relative luminance and contrast ratio; the
// scrim a line of text needs to reach a ratio against the brightest of what is under it; and a
// coarse map of a picture's brightest pixels to look that up in. Colors are 0xRRGGBB, blended
// as Direct2D blends an 8-bit target: on the sRGB values. Pure, unit tested.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "core/video/layout/band_grid.h"

namespace foc::video::layout {

// WCAG 2's least contrast for text (AA, normal size).
inline constexpr double kReadable = 4.5;
// And for large text: 18 pt (24 px) or more, or 14 pt (18.7 px) bold, as a desktop shows it. From a
// couch 9 ft from a 55-inch TV a 1080p pixel spans about 0.62 of a desktop pixel's angle: of
// layout C's lines only the title (50 px semibold) is large there.
inline constexpr double kReadableLarge = 3.0;

// A ratio with room for the encoder (4:2:0, limited range, quantized), which moves colors a few
// levels: measured 4.36-4.69:1 on decoded frames when a scrim aimed at 4.5:1 exactly (2026-12-07,
// C3 over a bright cover) - so 5:1 for 4.5:1, and the same share more for any other.
[[nodiscard]] constexpr double aimed(double ratio) noexcept {
  constexpr double kAimedReadable = 5.0;
  return ratio * kAimedReadable / kReadable;
}

// An sRGB channel (0-1) as linear light.
[[nodiscard]] double linear_light(double channel) noexcept;
// Relative luminance (0 black - 1 white).
[[nodiscard]] double luminance(std::uint32_t rgb) noexcept;
// The contrast ratio of two luminances, the lighter over the darker (1 - 21).
[[nodiscard]] double contrast(double one, double other) noexcept;
// `scrim` laid over `ground` at `alpha` (0-1).
[[nodiscard]] std::uint32_t blend(std::uint32_t ground, std::uint32_t scrim, double alpha) noexcept;
// The least alpha of `scrim` over `ground` that gives `text` `ratio` against it: 0 when the
// ground alone does, 1 when even a full scrim falls short (then as near as it gets).
[[nodiscard]] float scrim_alpha(std::uint32_t text, std::uint32_t ground, std::uint32_t scrim,
                                double ratio = kReadable) noexcept;

// A picture's brightest pixel (by luminance) in each cell of a grid laid over it.
struct BrightGrid {
  static constexpr std::uint32_t kCells = 16;  // each way
  std::array<std::uint32_t, static_cast<std::size_t>(kCells) * kCells> brightest{};
  bool known = false;
};

// From 32-bit pixels, blue first (premultiplied, as decoded covers are), `stride` bytes a row.
void fill_bright_grid(std::span<const std::byte> pixels, std::uint32_t width, std::uint32_t height,
                      std::uint32_t stride, BrightGrid& out) noexcept;
// The brightest pixel under a part of the picture - `part` in shares of it (0-1 each way);
// black where nothing is known or the part misses the picture.
[[nodiscard]] std::uint32_t brightest_in(const BrightGrid& grid, const Box& part) noexcept;
// A box on the canvas as shares of a picture's `from` part (shares of the picture) drawn into
// `drawn` on the canvas.
[[nodiscard]] Box share_of(const Box& box, const Box& drawn, const Box& from) noexcept;
// The brighter of two colors.
[[nodiscard]] std::uint32_t brighter(std::uint32_t one, std::uint32_t other) noexcept;

}  // namespace foc::video::layout
