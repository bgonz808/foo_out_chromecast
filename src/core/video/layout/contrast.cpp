#include "core/video/layout/contrast.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace foc::video::layout {
namespace {

constexpr unsigned kRedShift = 16;
constexpr unsigned kGreenShift = 8;
constexpr std::uint32_t kChannel = 0xFF;
constexpr double kChannelMost = 255.0;

constexpr double channel_of(std::uint32_t rgb, unsigned shift) noexcept {
  return static_cast<double>((rgb >> shift) & kChannel) / kChannelMost;
}

// Each 8-bit channel value as linear light: a picture's pixels are looked up, not computed.
const std::array<double, 256>& linear_table() noexcept {
  static const std::array<double, 256> table = [] {
    std::array<double, 256> made{};
    for (std::size_t value = 0; value < made.size(); ++value) {
      made.at(value) = linear_light(static_cast<double>(value) / kChannelMost);
    }
    return made;
  }();
  return table;
}

}  // namespace

double linear_light(double channel) noexcept {
  // WCAG 2's sRGB transfer (its 0.04045 knee, as sRGB itself has it).
  constexpr double kKnee = 0.04045;
  constexpr double kSlope = 12.92;
  constexpr double kOffset = 0.055;
  constexpr double kScale = 1.055;
  constexpr double kGamma = 2.4;
  return channel <= kKnee ? channel / kSlope : std::pow((channel + kOffset) / kScale, kGamma);
}

double luminance(std::uint32_t rgb) noexcept {
  constexpr double kRed = 0.2126;
  constexpr double kGreen = 0.7152;
  constexpr double kBlue = 0.0722;
  return (kRed * linear_light(channel_of(rgb, kRedShift))) +
         (kGreen * linear_light(channel_of(rgb, kGreenShift))) + (kBlue * linear_light(channel_of(rgb, 0)));
}

double contrast(double one, double other) noexcept {
  constexpr double kFlare = 0.05;
  return (std::max(one, other) + kFlare) / (std::min(one, other) + kFlare);
}

std::uint32_t blend(std::uint32_t ground, std::uint32_t scrim, double alpha) noexcept {
  const double share = std::clamp(alpha, 0.0, 1.0);
  std::uint32_t out = 0;
  for (const unsigned shift : {kRedShift, kGreenShift, 0U}) {
    const double mixed = (channel_of(ground, shift) * (1.0 - share)) + (channel_of(scrim, shift) * share);
    out |= static_cast<std::uint32_t>(std::lround(mixed * kChannelMost)) << shift;
  }
  return out;
}

float scrim_alpha(std::uint32_t text, std::uint32_t ground, std::uint32_t scrim, double ratio) noexcept {
  const double text_light = luminance(text);
  const auto reads = [&](double alpha) {
    return contrast(text_light, luminance(blend(ground, scrim, alpha))) >= ratio;
  };
  if (reads(0.0)) {
    return 0.0F;
  }
  if (!reads(1.0)) {
    return 1.0F;
  }
  // The contrast grows with the alpha (a scrim darker than the text): halve the step until a
  // 256th of the way - the 8 bits it is drawn with - and keep the side that reads.
  constexpr int kSteps = 8;
  double low = 0.0;
  double high = 1.0;
  for (int step = 0; step < kSteps; ++step) {
    const double middle = (low + high) / 2.0;
    if (reads(middle)) {
      high = middle;
    } else {
      low = middle;
    }
  }
  return static_cast<float>(high);
}

void fill_bright_grid(std::span<const std::byte> pixels, std::uint32_t width, std::uint32_t height,
                      std::uint32_t stride, BrightGrid& out) noexcept {
  constexpr std::uint32_t kBytesPerPixel = 4;
  out.brightest.fill(0);
  out.known = false;
  if (width == 0 || height == 0 || stride < width * kBytesPerPixel ||
      pixels.size() <
          (static_cast<std::size_t>(stride) * (height - 1)) + (std::size_t{width} * kBytesPerPixel)) {
    return;
  }
  constexpr double kRed = 0.2126;
  constexpr double kGreen = 0.7152;
  constexpr double kBlue = 0.0722;
  const std::array<double, 256>& table = linear_table();
  std::array<double, static_cast<std::size_t>(BrightGrid::kCells) * BrightGrid::kCells> lightest{};
  lightest.fill(-1.0);
  for (std::uint32_t row = 0; row < height; ++row) {
    const std::uint32_t cell_row = (row * BrightGrid::kCells) / height;
    for (std::uint32_t column = 0; column < width; ++column) {
      const std::size_t at =
          (static_cast<std::size_t>(row) * stride) + (std::size_t{column} * kBytesPerPixel);
      const auto blue = std::to_integer<std::uint32_t>(pixels[at]);
      const auto green = std::to_integer<std::uint32_t>(pixels[at + 1]);
      const auto red = std::to_integer<std::uint32_t>(pixels[at + 2]);
      const std::uint32_t rgb = (red << kRedShift) | (green << kGreenShift) | blue;
      const std::size_t cell =
          (static_cast<std::size_t>(cell_row) * BrightGrid::kCells) + ((column * BrightGrid::kCells) / width);
      const double light = (kRed * table.at(red)) + (kGreen * table.at(green)) + (kBlue * table.at(blue));
      if (light > lightest.at(cell)) {
        lightest.at(cell) = light;
        out.brightest.at(cell) = rgb;
      }
    }
  }
  out.known = true;
}

std::uint32_t brightest_in(const BrightGrid& grid, const Box& part) noexcept {
  if (!grid.known || part.empty() || part.right <= 0.0F || part.bottom <= 0.0F || part.left >= 1.0F ||
      part.top >= 1.0F) {
    return 0;
  }
  constexpr auto kCells = static_cast<float>(BrightGrid::kCells);
  const auto cell = [](float share) {
    return static_cast<std::uint32_t>(std::clamp(share * kCells, 0.0F, kCells - 1.0F));
  };
  // The cells the part touches; an edge that lands on a cell's border takes the cell before.
  const auto last = [](float share) {
    return static_cast<std::uint32_t>(std::clamp(std::ceil(share * kCells) - 1.0F, 0.0F, kCells - 1.0F));
  };
  std::uint32_t best = 0;
  double lightest = -1.0;
  for (std::uint32_t row = cell(part.top); row <= last(part.bottom); ++row) {
    for (std::uint32_t column = cell(part.left); column <= last(part.right); ++column) {
      const std::uint32_t rgb =
          grid.brightest.at((static_cast<std::size_t>(row) * BrightGrid::kCells) + column);
      const double light = luminance(rgb);
      if (light > lightest) {
        lightest = light;
        best = rgb;
      }
    }
  }
  return best;
}

Box share_of(const Box& box, const Box& drawn, const Box& from) noexcept {
  if (drawn.empty()) {
    return {};
  }
  const auto across = [&](float along) {
    return from.left + (((along - drawn.left) / drawn.width()) * from.width());
  };
  const auto down = [&](float at) {
    return from.top + (((at - drawn.top) / drawn.height()) * from.height());
  };
  return Box{
      .left = across(box.left), .top = down(box.top), .right = across(box.right), .bottom = down(box.bottom)};
}

std::uint32_t brighter(std::uint32_t one, std::uint32_t other) noexcept {
  return luminance(other) > luminance(one) ? other : one;
}

}  // namespace foc::video::layout
