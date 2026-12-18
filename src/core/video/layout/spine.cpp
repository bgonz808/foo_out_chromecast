#include "core/video/layout/spine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/contrast.h"

namespace foc::video::layout {
namespace {

// The columns averaged at each edge: this share of the cover's width (at least one).
constexpr float kEdgeShare = 0.03F;
constexpr float kHalf = 0.5F;
constexpr std::wstring_view kTrimmed = L" \t\u00B7\u2022\u2013\u2014-|/,;:";

}  // namespace

SpineSpans spine_spans(const std::array<float, kSpineParts>& widths, float length, float gap,
                       float least) noexcept {
  SpineSpans made;
  float total = 0.0F;
  std::size_t count = 0;
  for (const float width : widths) {
    if (width > 0.0F) {
      total += width;
      ++count;
    }
  }
  if (count == 0 || length <= 0.0F) {
    return made;
  }
  const float room = std::max(length - (gap * static_cast<float>(count - 1)), 0.0F);
  made.scale = std::clamp(room / total, std::min(least, 1.0F), 1.0F);
  // (Still too long at the least size: each cut to its share of the room.)
  const float cut = total * made.scale > room ? room / (total * made.scale) : 1.0F;
  std::array<float, kSpineParts> sizes{};
  for (std::size_t at = 0; at < kSpineParts; ++at) {
    sizes.at(at) = widths.at(at) > 0.0F ? widths.at(at) * made.scale * cut : 0.0F;
  }
  auto& [first, middle, last] = made.parts;
  first = SpineSpan{.start = 0.0F, .room = sizes[0]};
  last = SpineSpan{.start = length - sizes[2], .room = sizes[2]};
  if (sizes[1] > 0.0F) {
    const float earliest = sizes[0] > 0.0F ? sizes[0] + gap : 0.0F;
    const float latest = (sizes[2] > 0.0F ? length - sizes[2] - gap : length) - sizes[1];
    middle = SpineSpan{.start = std::max(std::min((length - sizes[1]) * kHalf, latest), earliest),
                       .room = sizes[1]};
  }
  return made;
}

std::wstring_view spine_trimmed(std::wstring_view text) noexcept {
  const std::size_t first = text.find_first_not_of(kTrimmed);
  if (first == std::wstring_view::npos) {
    return {};
  }
  return text.substr(first, text.find_last_not_of(kTrimmed) - first + 1);
}

void make_spine_art(std::span<const std::byte> pixels, std::uint32_t width, std::uint32_t height,
                    const Box& crop, SpineArt& out) noexcept {
  constexpr std::size_t kBytes = 4;
  out = SpineArt{};
  if (width == 0 || height == 0 || pixels.size() < static_cast<std::size_t>(width) * height * kBytes) {
    return;
  }
  const auto at = [](float share, std::uint32_t pixels_across) {
    return static_cast<std::uint32_t>(std::clamp(std::lround(share * static_cast<float>(pixels_across)), 0L,
                                                 static_cast<long>(pixels_across)));
  };
  const std::uint32_t left = at(crop.left, width);
  const std::uint32_t right = std::max(at(crop.right, width), left + 1);
  const std::uint32_t top = at(crop.top, height);
  const std::uint32_t bottom = std::max(at(crop.bottom, height), top + 1);
  if (right > width || bottom > height) {
    return;
  }
  const std::uint32_t columns = std::max<std::uint32_t>(
      1, static_cast<std::uint32_t>(std::lround(kEdgeShare * static_cast<float>(right - left))));
  const std::uint32_t tall = bottom - top;
  const auto average = [&](std::uint32_t from_column, std::uint32_t from_row, std::uint32_t to_row) {
    std::array<std::uint64_t, 3> sums{};
    std::uint64_t count = 0;
    for (std::uint32_t row = from_row; row < to_row; ++row) {
      for (std::uint32_t column = from_column; column < from_column + columns; ++column) {
        const std::size_t place = ((static_cast<std::size_t>(row) * width) + column) * kBytes;
        for (std::size_t channel = 0; channel < sums.size(); ++channel) {
          sums.at(channel) += std::to_integer<std::uint32_t>(pixels[place + channel]);
        }
        ++count;
      }
    }
    // (Blue first: as 0xRRGGBB, blue the low byte.)
    const auto mean = [&](std::size_t channel) {
      return static_cast<std::uint32_t>((sums.at(channel) + (count / 2)) / std::max<std::uint64_t>(count, 1));
    };
    return (mean(2) << 16U) | (mean(1) << 8U) | mean(0);
  };
  for (std::size_t step = 0; step < SpineArt::kSteps; ++step) {
    const std::uint32_t from = top + static_cast<std::uint32_t>(step * tall / SpineArt::kSteps);
    const std::uint32_t to =
        std::max(top + static_cast<std::uint32_t>((step + 1) * tall / SpineArt::kSteps), from + 1);
    out.left.at(step) = average(left, from, std::min(to, bottom));
    out.right.at(step) = average(right - std::min(columns, right - left), from, std::min(to, bottom));
  }
  out.known = true;
}

bool spine_ink_black(std::span<const std::uint32_t> strip) noexcept {
  constexpr std::uint32_t kBlack = 0x000000;
  constexpr std::uint32_t kWhite = 0xFFFFFF;
  constexpr double kUnmet = 1.0E9;  // (above any contrast: 21 at most)
  double on_black = kUnmet;
  double on_white = kUnmet;
  for (const std::uint32_t colour : strip) {
    const double light = luminance(colour);
    on_black = std::min(on_black, contrast(light, luminance(kBlack)));
    on_white = std::min(on_white, contrast(light, luminance(kWhite)));
  }
  return on_black > on_white;
}

float spine_scrim(std::span<const std::uint32_t> strip, std::uint32_t text, std::uint32_t scrim,
                  double ratio) noexcept {
  float most = 0.0F;
  for (const std::uint32_t colour : strip) {
    most = std::max(most, scrim_alpha(text, colour, scrim, ratio));
  }
  return most;
}

}  // namespace foc::video::layout
