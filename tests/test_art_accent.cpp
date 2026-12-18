// The accent a cover suggests (core/video/layout/art_accent.h): its most present vivid hue, lit and
// colored enough to be seen; none for grays or a cover with too little color.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "core/video/layout/art_accent.h"
#include "testing.h"

namespace {

using foc::video::layout::art_accent;
using foc::video::layout::ArtAccent;

constexpr std::uint32_t kSide = 128;
constexpr std::uint32_t kStride = kSide * 4;

// A cover of `base`, with `share` of its rows (from the top) in `other` (0xRRGGBB each).
std::vector<std::byte> cover(std::uint32_t base, std::uint32_t other = 0, double share = 0.0) {
  std::vector<std::byte> pixels(static_cast<std::size_t>(kStride) * kSide);
  const auto rows = static_cast<std::uint32_t>(std::lround(share * kSide));
  for (std::uint32_t row = 0; row < kSide; ++row) {
    const std::uint32_t colour = row < rows ? other : base;
    for (std::uint32_t column = 0; column < kSide; ++column) {
      const std::size_t at = (static_cast<std::size_t>(row) * kStride) + (std::size_t{column} * 4);
      pixels[at] = static_cast<std::byte>(colour & 0xFFU);
      pixels[at + 1] = static_cast<std::byte>((colour >> 8U) & 0xFFU);
      pixels[at + 2] = static_cast<std::byte>((colour >> 16U) & 0xFFU);
      pixels[at + 3] = std::byte{0xFF};
    }
  }
  return pixels;
}

ArtAccent of(const std::vector<std::byte>& pixels) {
  return art_accent(std::span(pixels), kSide, kSide, kStride);
}

int red(std::uint32_t rgb) {
  return static_cast<int>((rgb >> 16U) & 0xFFU);
}
int green(std::uint32_t rgb) {
  return static_cast<int>((rgb >> 8U) & 0xFFU);
}
int blue(std::uint32_t rgb) {
  return static_cast<int>(rgb & 0xFFU);
}

FOC_TEST(art_accent_takes_the_vivid_hue) {
  // A red cover: a red accent.
  const ArtAccent reds = of(cover(0xC0203A));
  FOC_CHECK(reds.known && red(reds.rgb) > 150 && green(reds.rgb) < 90 && blue(reds.rgb) < 110);
  // Mostly gray with a band of blue: the blue, not the gray.
  const ArtAccent blues = of(cover(0x808080, 0x1E5AD2, 0.2));
  FOC_CHECK(blues.known && blue(blues.rgb) > red(blues.rgb) + 60 && blue(blues.rgb) > green(blues.rgb) + 30);
  // A dull green, darker than a bar could show: lit and colored more, its hue kept.
  const ArtAccent dull = of(cover(0x1C3A1C));
  FOC_CHECK(dull.known && green(dull.rgb) > 120 && green(dull.rgb) > red(dull.rgb) + 50 &&
            green(dull.rgb) > blue(dull.rgb) + 50);
}

FOC_TEST(art_accent_none_for_grays_or_too_little_color) {
  FOC_CHECK(!of(cover(0x7A7A7A)).known);
  FOC_CHECK(!of(cover(0x101010, 0xF0F0F0, 0.5)).known);
  // A sliver of color (under one percent of the cover): none.
  FOC_CHECK(!of(cover(0x606060, 0xE02020, 0.005)).known);
  // Nothing to read: none.
  FOC_CHECK(!art_accent({}, 0, 0, 0).known);
  const std::vector<std::byte> short_pixels(16);
  FOC_CHECK(!art_accent(std::span(short_pixels), kSide, kSide, kStride).known);
}

FOC_TEST(art_accent_the_larger_hue_wins) {
  // Two hues: the one that covers more.
  const ArtAccent mostly_orange = of(cover(0xE07818, 0x2080E0, 0.3));
  FOC_CHECK(mostly_orange.known && red(mostly_orange.rgb) > blue(mostly_orange.rgb) + 80);
  const ArtAccent mostly_blue = of(cover(0xE07818, 0x2080E0, 0.7));
  FOC_CHECK(mostly_blue.known && blue(mostly_blue.rgb) > red(mostly_blue.rgb) + 80);
}

}  // namespace
