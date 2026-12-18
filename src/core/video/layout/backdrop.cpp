#include "core/video/layout/backdrop.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "core/video/layout/contrast.h"

namespace foc::video::layout {
namespace {

constexpr std::uint32_t kSide = Backdrop::kSide;
constexpr std::size_t kCells = static_cast<std::size_t>(kSide) * kSide;
constexpr std::size_t kChannels = 3;
using Plane = std::array<float, kCells * kChannels>;

// One pass of a box blur along rows (`across`) or columns, its edges held.
void box_pass(const Plane& from, Plane& into, bool across) noexcept {
  constexpr int kRadius = 2;
  constexpr float kWidth = (2.0F * kRadius) + 1.0F;
  constexpr int kLast = static_cast<int>(kSide) - 1;
  for (int row = 0; row <= kLast; ++row) {
    for (int column = 0; column <= kLast; ++column) {
      std::array<float, kChannels> sum{};
      for (int step = -kRadius; step <= kRadius; ++step) {
        const int along = across ? std::clamp(column + step, 0, kLast) : column;
        const int down = across ? row : std::clamp(row + step, 0, kLast);
        const std::size_t at =
            ((static_cast<std::size_t>(down) * kSide) + static_cast<std::size_t>(along)) * kChannels;
        for (std::size_t channel = 0; channel < kChannels; ++channel) {
          sum.at(channel) += from.at(at + channel);
        }
      }
      const std::size_t out =
          ((static_cast<std::size_t>(row) * kSide) + static_cast<std::size_t>(column)) * kChannels;
      for (std::size_t channel = 0; channel < kChannels; ++channel) {
        into.at(out + channel) = sum.at(channel) / kWidth;
      }
    }
  }
}

}  // namespace

void make_backdrop(std::span<const std::byte> pixels, std::uint32_t width, std::uint32_t height,
                   std::uint32_t stride, Backdrop& out) noexcept {
  constexpr std::uint32_t kBytesPerPixel = 4;
  constexpr int kPasses = 3;  // three box blurs: near enough a Gaussian
  constexpr float kChannelMost = 255.0F;
  constexpr std::uint32_t kOpaque = 0xFF000000U;
  constexpr unsigned kRedShift = 16;
  constexpr unsigned kGreenShift = 8;
  out.known = false;
  out.bright.known = false;
  if (width == 0 || height == 0 || stride < width * kBytesPerPixel ||
      pixels.size() <
          (static_cast<std::size_t>(stride) * (height - 1)) + (std::size_t{width} * kBytesPerPixel)) {
    return;
  }
  // Shrunk: each of the backdrop's pixels the mean of the cover's under it.
  Plane sums{};
  std::array<float, kCells> counts{};
  for (std::uint32_t row = 0; row < height; ++row) {
    const std::size_t cell_row = (static_cast<std::size_t>(row) * kSide) / height;
    for (std::uint32_t column = 0; column < width; ++column) {
      const std::size_t at =
          (static_cast<std::size_t>(row) * stride) + (std::size_t{column} * kBytesPerPixel);
      const std::size_t cell = (cell_row * kSide) + ((static_cast<std::size_t>(column) * kSide) / width);
      // Stored blue, green, red: kept red, green, blue.
      sums.at((cell * kChannels) + 0) += static_cast<float>(std::to_integer<unsigned>(pixels[at + 2]));
      sums.at((cell * kChannels) + 1) += static_cast<float>(std::to_integer<unsigned>(pixels[at + 1]));
      sums.at((cell * kChannels) + 2) += static_cast<float>(std::to_integer<unsigned>(pixels[at]));
      counts.at(cell) += 1.0F;
    }
  }
  Plane one{};
  for (std::size_t cell = 0; cell < kCells; ++cell) {
    for (std::size_t channel = 0; channel < kChannels; ++channel) {
      one.at((cell * kChannels) + channel) =
          counts.at(cell) > 0.0F ? sums.at((cell * kChannels) + channel) / counts.at(cell) : 0.0F;
    }
  }
  Plane other{};
  for (int pass = 0; pass < kPasses; ++pass) {
    box_pass(one, other, true);
    box_pass(other, one, false);
  }
  for (std::size_t cell = 0; cell < kCells; ++cell) {
    const auto channel = [&](std::size_t which) {
      const float kept = one.at((cell * kChannels) + which) * static_cast<float>(Backdrop::kKept);
      return static_cast<std::uint32_t>(std::lround(std::clamp(kept, 0.0F, kChannelMost)));
    };
    out.pixels.at(cell) = kOpaque | (channel(0) << kRedShift) | (channel(1) << kGreenShift) | channel(2);
  }
  fill_bright_grid(std::as_bytes(std::span(out.pixels)), kSide, kSide, kSide * kBytesPerPixel, out.bright);
  out.known = true;
}

Surround surround_of(const Backdrop& backdrop, const Box& crop, float strength) noexcept {
  Surround made;
  if (!backdrop.known) {
    return made;
  }
  constexpr auto kLast = static_cast<float>(kSide);
  const auto first_row = static_cast<std::uint32_t>(std::clamp(crop.top * kLast, 0.0F, kLast - 1.0F));
  const auto end_row = static_cast<std::uint32_t>(std::clamp(std::ceil(crop.bottom * kLast), 1.0F, kLast));
  const auto first_column = static_cast<std::uint32_t>(std::clamp(crop.left * kLast, 0.0F, kLast - 1.0F));
  const auto end_column = static_cast<std::uint32_t>(std::clamp(std::ceil(crop.right * kLast), 1.0F, kLast));
  if (end_row <= first_row || end_column <= first_column) {
    return made;
  }
  const std::uint32_t middle_row = first_row + ((end_row - first_row + 1) / 2);
  const auto tint = [&](std::uint32_t from, std::uint32_t to, std::array<float, 3>& into) {
    std::array<double, kChannels> sum{};
    std::size_t count = 0;
    for (std::uint32_t row = from; row < to; ++row) {
      for (std::uint32_t column = first_column; column < end_column; ++column) {
        const std::uint32_t pixel = backdrop.pixels.at((static_cast<std::size_t>(row) * kSide) + column);
        constexpr double kByte = 255.0;
        constexpr std::uint32_t kMask = 0xFFU;
        sum[0] += linear_light(static_cast<double>((pixel >> 16U) & kMask) / kByte);  // (red)
        sum[1] += linear_light(static_cast<double>((pixel >> 8U) & kMask) / kByte);
        sum[2] += linear_light(static_cast<double>(pixel & kMask) / kByte);
        ++count;
      }
    }
    const double mean = (sum[0] + sum[1] + sum[2]) / 3.0;
    constexpr double kLeast = 1e-6;
    if (count == 0 || !(mean > kLeast)) {
      return;
    }
    for (std::size_t channel = 0; channel < kChannels; ++channel) {
      const auto hue = static_cast<float>(sum.at(channel) / mean);
      into.at(channel) = 1.0F + ((hue - 1.0F) * std::clamp(strength, 0.0F, 1.0F));
    }
  };
  tint(first_row, std::max(middle_row, first_row + 1), made.above);
  tint(std::min(middle_row, end_row - 1), end_row, made.below);
  return made;
}

}  // namespace foc::video::layout
