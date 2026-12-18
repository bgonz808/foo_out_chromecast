// Text that reads on any cover (core/video/layout/contrast.h, backdrop.h): WCAG's luminance and
// ratio, the least scrim for a ratio and the ratios aimed at (text_look.h), the brightest pixel under
// a line, and the band's backdrop and the light it sends the cases.
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "core/video/layout/backdrop.h"
#include "core/video/layout/contrast.h"
#include "core/video/layout/text_look.h"
#include "testing.h"

namespace {

using foc::video::layout::Backdrop;
using foc::video::layout::blend;
using foc::video::layout::Box;
using foc::video::layout::brightest_in;
using foc::video::layout::BrightGrid;
using foc::video::layout::Contrast;
using foc::video::layout::contrast;
using foc::video::layout::contrast_aim;
using foc::video::layout::fill_bright_grid;
using foc::video::layout::kReadable;
using foc::video::layout::kReadableLarge;
using foc::video::layout::luminance;
using foc::video::layout::scrim_alpha;
using foc::video::layout::share_of;
using foc::video::layout::Surround;
using foc::video::layout::surround_of;

constexpr std::uint32_t kWhite = 0xFFFFFF;
constexpr std::uint32_t kBlack = 0x000000;
constexpr std::uint32_t kBright = 0xF2F4F8;  // the title's color
constexpr std::uint32_t kDim = 0xA8AEBC;     // the small lines'
constexpr std::uint32_t kScrim = 0x08080C;

FOC_TEST(contrast_wcag_endpoints) {
  FOC_CHECK(std::fabs(luminance(kWhite) - 1.0) < 1e-9 && luminance(kBlack) == 0.0);
  FOC_CHECK(std::fabs(contrast(luminance(kWhite), luminance(kBlack)) - 21.0) < 1e-9);
  FOC_CHECK(std::fabs(contrast(0.2, 0.7) - contrast(0.7, 0.2)) < 1e-12);
  FOC_CHECK(blend(kWhite, kBlack, 0.5) == 0x808080U && blend(0x102030, kBlack, 0.0) == 0x102030U);
}

FOC_TEST(contrast_no_scrim_where_the_ground_is_dark_enough) {
  FOC_CHECK(scrim_alpha(kBright, kBlack, kScrim) == 0.0F);
  FOC_CHECK(scrim_alpha(kDim, 0x101418, kScrim) == 0.0F);
}

FOC_TEST(contrast_the_least_scrim_that_reads) {
  for (const std::uint32_t text : {kBright, 0xD6DAE2U, kDim}) {
    for (const std::uint32_t ground : {kWhite, 0xF8D878U, 0x60A0E0U, 0x808080U}) {
      const float alpha = scrim_alpha(text, ground, kScrim);
      const double reached =
          contrast(luminance(text), luminance(blend(ground, kScrim, static_cast<double>(alpha))));
      FOC_CHECK(alpha > 0.0F && alpha < 1.0F);
      FOC_CHECK(reached >= kReadable);
      // Least: a 256th less does not read.
      const double short_of = contrast(
          luminance(text), luminance(blend(ground, kScrim, static_cast<double>(alpha) - (1.0 / 256.0))));
      FOC_CHECK(short_of < kReadable + 0.05);
    }
  }
  // Dim text needs more than bright text on the same ground.
  FOC_CHECK(scrim_alpha(kDim, kWhite, kScrim) > scrim_alpha(kBright, kWhite, kScrim));
  // Text no dark scrim can save (dark on black) says so.
  FOC_CHECK(scrim_alpha(0x303030, kBlack, kScrim) == 1.0F);
}

// Each aim is above its WCAG ratio by the same share (room for the encoder): Strong 4.5:1 and the
// title 3:1, Light 3:1 throughout.
FOC_TEST(contrast_aims) {
  constexpr double kRoom = 5.0 / kReadable;
  FOC_CHECK(contrast_aim(Contrast::Strong, false) == 5.0);
  FOC_CHECK(std::fabs(contrast_aim(Contrast::Strong, true) - (kReadableLarge * kRoom)) < 1e-12);
  FOC_CHECK(std::fabs(contrast_aim(Contrast::Light, false) - contrast_aim(Contrast::Strong, true)) < 1e-12);
  FOC_CHECK(std::fabs(contrast_aim(Contrast::Light, true) - contrast_aim(Contrast::Light, false)) < 1e-12);
  const double strong = contrast_aim(Contrast::Strong, false);
  const double light = contrast_aim(Contrast::Light, false);
  // Light: a lighter scrim than Strong wherever one is needed, and still 3:1 and more.
  for (const std::uint32_t text : {kBright, 0xD6DAE2U, kDim}) {
    for (const std::uint32_t ground : {kWhite, 0xF8D878U, 0x60A0E0U}) {
      const float lighter = scrim_alpha(text, ground, kScrim, light);
      FOC_CHECK(lighter < scrim_alpha(text, ground, kScrim, strong));
      FOC_CHECK(contrast(luminance(text), luminance(blend(ground, kScrim, static_cast<double>(lighter)))) >=
                kReadableLarge);
    }
  }
  // A ground the bright title reads on at 3:1 already needs no Light scrim, but a Strong one.
  FOC_CHECK(scrim_alpha(kBright, 0x707070, kScrim, light) == 0.0F);
  FOC_CHECK(scrim_alpha(kBright, 0x707070, kScrim, strong) > 0.0F);
}

// A picture of `side` pixels a side, dark gray, with one white pixel at (x, y).
std::vector<std::byte> picture_with_spark(std::uint32_t side, std::uint32_t column, std::uint32_t row) {
  std::vector<std::byte> pixels(static_cast<std::size_t>(side) * side * 4, std::byte{0x20});
  const std::size_t at = ((static_cast<std::size_t>(row) * side) + column) * 4;
  for (std::size_t channel = 0; channel < 4; ++channel) {
    pixels.at(at + channel) = std::byte{0xFF};
  }
  return pixels;
}

FOC_TEST(contrast_the_brightest_under_a_line) {
  constexpr std::uint32_t kSide = 64;
  const std::vector<std::byte> pixels = picture_with_spark(kSide, 50, 10);
  BrightGrid grid;
  fill_bright_grid(pixels, kSide, kSide, kSide * 4, grid);
  FOC_CHECK(grid.known);
  FOC_CHECK(brightest_in(grid, Box{.left = 0.7F, .top = 0.1F, .right = 0.9F, .bottom = 0.2F}) == kWhite);
  FOC_CHECK(brightest_in(grid, Box{.left = 0.0F, .top = 0.5F, .right = 1.0F, .bottom = 1.0F}) == 0x202020U);
  FOC_CHECK(brightest_in(grid, Box{.left = 1.2F, .top = 0.0F, .right = 1.5F, .bottom = 1.0F}) ==
            0U);  // off it
  // A line on the canvas, over a picture drawn into a box from part of it.
  const Box drawn{.left = 100.0F, .top = 200.0F, .right = 300.0F, .bottom = 400.0F};
  const Box whole{.left = 0.0F, .top = 0.0F, .right = 1.0F, .bottom = 1.0F};
  const Box line =
      share_of(Box{.left = 150.0F, .top = 200.0F, .right = 250.0F, .bottom = 300.0F}, drawn, whole);
  FOC_CHECK(std::fabs(line.left - 0.25F) < 1e-6F && std::fabs(line.right - 0.75F) < 1e-6F &&
            std::fabs(line.bottom - 0.5F) < 1e-6F);
  const Box crop{.left = 0.0F, .top = 0.25F, .right = 1.0F, .bottom = 0.75F};
  const Box cropped =
      share_of(Box{.left = 100.0F, .top = 300.0F, .right = 300.0F, .bottom = 400.0F}, drawn, crop);
  FOC_CHECK(std::fabs(cropped.top - 0.5F) < 1e-6F && std::fabs(cropped.bottom - 0.75F) < 1e-6F);
}

FOC_TEST(contrast_backdrop_is_the_cover_darkened) {
  constexpr std::uint32_t kSide = 96;
  const std::vector<std::byte> white(static_cast<std::size_t>(kSide) * kSide * 4, std::byte{0xFF});
  Backdrop backdrop;
  foc::video::layout::make_backdrop(white, kSide, kSide, kSide * 4, backdrop);
  FOC_CHECK(backdrop.known && backdrop.bright.known);
  const auto kept = static_cast<std::uint32_t>(std::lround(255.0 * Backdrop::kKept));
  const std::uint32_t expected = 0xFF000000U | (kept << 16U) | (kept << 8U) | kept;
  FOC_CHECK(backdrop.pixels.front() == expected && backdrop.pixels.back() == expected);
  // Blurred: a white square on black spreads past its edges, and stays no brighter than kept.
  std::vector<std::byte> square(static_cast<std::size_t>(kSide) * kSide * 4, std::byte{0});
  for (std::uint32_t row = 40; row < 56; ++row) {
    for (std::uint32_t column = 40; column < 56; ++column) {
      for (std::size_t channel = 0; channel < 4; ++channel) {
        square.at((((static_cast<std::size_t>(row) * kSide) + column) * 4) + channel) = std::byte{0xFF};
      }
    }
  }
  foc::video::layout::make_backdrop(square, kSide, kSide, kSide * 4, backdrop);
  const std::uint32_t middle = backdrop.pixels.at((24 * Backdrop::kSide) + 24) & 0xFFU;
  const std::uint32_t beyond = backdrop.pixels.at((24 * Backdrop::kSide) + 30) & 0xFFU;  // 3 past its edge
  const std::uint32_t corner = backdrop.pixels.front() & 0xFFU;
  FOC_CHECK(middle > beyond && beyond > corner && corner == 0U && middle <= kept);
  std::array<std::byte, 4> one{};
  foc::video::layout::make_backdrop(one, 2, 2, 8, backdrop);  // too few bytes: none
  FOC_CHECK(!backdrop.known);
}

FOC_TEST(contrast_backdrop_light_takes_its_hue_not_its_brightness) {
  const Box whole{.left = 0.0F, .top = 0.0F, .right = 1.0F, .bottom = 1.0F};
  Backdrop backdrop;
  FOC_CHECK(surround_of(backdrop, whole) == Surround{});  // (none: white)
  // Warm above, blue below, and dark: the tints lean that way, their channels' mean 1 either way.
  backdrop.known = true;
  for (std::uint32_t row = 0; row < Backdrop::kSide; ++row) {
    for (std::uint32_t column = 0; column < Backdrop::kSide; ++column) {
      backdrop.pixels.at((static_cast<std::size_t>(row) * Backdrop::kSide) + column) =
          row < Backdrop::kSide / 2 ? 0xFF402010U : 0xFF101040U;
    }
  }
  const Surround lit = surround_of(backdrop, whole);
  FOC_CHECK(lit.above[0] > lit.above[1] && lit.above[1] > lit.above[2]);
  FOC_CHECK(lit.below[2] > lit.below[0] && std::fabs(lit.below[0] - lit.below[1]) < 1e-4F);
  for (const std::array<float, 3>& tint : {lit.above, lit.below}) {
    FOC_CHECK(std::fabs(((tint[0] + tint[1] + tint[2]) / 3.0F) - 1.0F) < 1e-4F);
  }
  // Only so far from white; and only the part the band shows counts (its lower half all blue).
  FOC_CHECK(surround_of(backdrop, whole, 0.0F) == Surround{});
  const Surround shown = surround_of(backdrop, Box{.left = 0.0F, .top = 0.5F, .right = 1.0F, .bottom = 1.0F});
  for (std::size_t channel = 0; channel < 3; ++channel) {
    FOC_CHECK(std::fabs(shown.above.at(channel) - lit.below.at(channel)) < 1e-5F &&
              std::fabs(shown.below.at(channel) - lit.below.at(channel)) < 1e-5F);
  }
}

}  // namespace
