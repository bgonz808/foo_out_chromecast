#include "core/video/layout/art_accent.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace foc::video::layout {
namespace {

constexpr std::size_t kHues = 36;             // ten degrees each
constexpr std::uint32_t kSamplesAcross = 64;  // a grid of about this many a side is weighed
// A gray: less colorful than this (of 255), or than a quarter of its brightest channel (saturation).
constexpr int kLeastChroma = 24;
constexpr int kLeastSaturationOf = 4;
constexpr double kLeastShare = 0.01;  // the hue's weight, of every sample at full color
constexpr double kHueDegrees = 360.0;
constexpr double kSextant = 60.0;
constexpr double kChannelMost = 255.0;
// The accent's lightness and its least saturation (HSL): seen on the dark track and band.
constexpr double kLeastLightness = 0.50;
constexpr double kMostLightness = 0.65;
constexpr double kLeastSaturation = 0.55;

struct Weighed {
  double weight = 0.0;
  std::array<double, 3> sum{};  // red, green, blue, each times its weight
};

double hue_of(int red, int green, int blue, int most, int chroma) noexcept {
  // In sixths of the wheel: red's from 0, green's from 2, blue's from 4.
  constexpr double kSixths = 6.0;
  constexpr double kGreenFrom = 2.0;
  constexpr double kBlueFrom = 4.0;
  double hue = 0.0;
  if (most == red) {
    hue = std::fmod(static_cast<double>(green - blue) / chroma, kSixths);
  } else if (most == green) {
    hue = (static_cast<double>(blue - red) / chroma) + kGreenFrom;
  } else {
    hue = (static_cast<double>(red - green) / chroma) + kBlueFrom;
  }
  hue *= kSextant;
  return hue < 0.0 ? hue + kHueDegrees : hue;
}

// HSL (hue in degrees, the others 0-1) to 0xRRGGBB.
std::uint32_t from_hsl(double hue, double saturation, double lightness) noexcept {
  const double chroma = (1.0 - std::fabs((2.0 * lightness) - 1.0)) * saturation;
  const double part = chroma * (1.0 - std::fabs(std::fmod(hue / kSextant, 2.0) - 1.0));
  const double base = lightness - (chroma / 2.0);
  std::array<double, 3> rgb{};
  switch (static_cast<int>(hue / kSextant) % 6) {
    case 0:
      rgb = {chroma, part, 0.0};
      break;
    case 1:
      rgb = {part, chroma, 0.0};
      break;
    case 2:
      rgb = {0.0, chroma, part};
      break;
    case 3:
      rgb = {0.0, part, chroma};
      break;
    case 4:
      rgb = {part, 0.0, chroma};
      break;
    default:
      rgb = {chroma, 0.0, part};
      break;
  }
  const auto channel = [base](double value) {
    return static_cast<std::uint32_t>(std::lround(std::clamp(value + base, 0.0, 1.0) * kChannelMost));
  };
  constexpr unsigned kRed = 16;
  constexpr unsigned kGreen = 8;
  return (channel(rgb[0]) << kRed) | (channel(rgb[1]) << kGreen) | channel(rgb[2]);
}

}  // namespace

ArtAccent art_accent(std::span<const std::byte> pixels, std::uint32_t width, std::uint32_t height,
                     std::uint32_t stride) noexcept {
  constexpr std::uint32_t kBytesPerPixel = 4;
  if (width == 0 || height == 0 || stride < width * kBytesPerPixel ||
      pixels.size() <
          (static_cast<std::size_t>(stride) * (height - 1)) + (std::size_t{width} * kBytesPerPixel)) {
    return {};
  }
  const std::uint32_t step = std::max(1U, std::max(width, height) / kSamplesAcross);
  std::array<Weighed, kHues> hues{};
  std::size_t samples = 0;
  for (std::uint32_t row = step / 2; row < height; row += step) {
    for (std::uint32_t column = step / 2; column < width; column += step) {
      const std::size_t at =
          (static_cast<std::size_t>(row) * stride) + (std::size_t{column} * kBytesPerPixel);
      const int blue = std::to_integer<int>(pixels[at]);
      const int green = std::to_integer<int>(pixels[at + 1]);
      const int red = std::to_integer<int>(pixels[at + 2]);
      ++samples;
      const int most = std::max({red, green, blue});
      const int chroma = most - std::min({red, green, blue});
      if (chroma < kLeastChroma || chroma * kLeastSaturationOf < most) {
        continue;
      }
      const double hue = hue_of(red, green, blue, most, chroma);
      Weighed& into = hues.at(std::min(static_cast<std::size_t>(hue / (kHueDegrees / kHues)), kHues - 1));
      const auto weight = static_cast<double>(chroma);
      into.weight += weight;
      into.sum.at(0) += weight * red;
      into.sum.at(1) += weight * green;
      into.sum.at(2) += weight * blue;
    }
  }
  // The hue with the most weight, its neighbors' counted half (a hue across two bins is one hue).
  std::size_t best = 0;
  double best_score = -1.0;
  for (std::size_t hue = 0; hue < kHues; ++hue) {
    const double score =
        hues.at(hue).weight +
        (0.5 * (hues.at((hue + kHues - 1) % kHues).weight + hues.at((hue + 1) % kHues).weight));
    if (score > best_score) {
      best = hue;
      best_score = score;
    }
  }
  if (samples == 0 || best_score < kLeastShare * kChannelMost * static_cast<double>(samples)) {
    return {};
  }
  // Its color: the mean of its pixels and its neighbors', by weight.
  Weighed mean;
  for (const std::size_t hue : {(best + kHues - 1) % kHues, best, (best + 1) % kHues}) {
    mean.weight += hues.at(hue).weight;
    for (std::size_t channel = 0; channel < mean.sum.size(); ++channel) {
      mean.sum.at(channel) += hues.at(hue).sum.at(channel);
    }
  }
  const double red = mean.sum.at(0) / mean.weight / kChannelMost;
  const double green = mean.sum.at(1) / mean.weight / kChannelMost;
  const double blue = mean.sum.at(2) / mean.weight / kChannelMost;
  // Into HSL, then lit and colored enough.
  const double most = std::max({red, green, blue});
  const double least = std::min({red, green, blue});
  const double chroma = most - least;
  const double lightness = (most + least) / 2.0;
  const double saturation = chroma <= 0.0 ? 0.0 : chroma / (1.0 - std::fabs((2.0 * lightness) - 1.0));
  const double hue = hue_of(
      static_cast<int>(std::lround(red * kChannelMost)), static_cast<int>(std::lround(green * kChannelMost)),
      static_cast<int>(std::lround(blue * kChannelMost)), static_cast<int>(std::lround(most * kChannelMost)),
      std::max(1, static_cast<int>(std::lround(chroma * kChannelMost))));
  return ArtAccent{.rgb = from_hsl(hue, std::clamp(saturation, kLeastSaturation, 1.0),
                                   std::clamp(lightness, kLeastLightness, kMostLightness)),
                   .known = true};
}

}  // namespace foc::video::layout
