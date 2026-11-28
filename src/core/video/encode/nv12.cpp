#include "nv12.h"

#include <cstddef>
#include <cstdint>
#include <span>

namespace foc::video {
namespace {

// BT.709, limited range, as whole numbers scaled by 65536 (so that the result is the
// sum divided by 65536, with rounding; for colour the 128 is added before dividing,
// so that what is divided is never negative).
//   Y  = 16  + 219 * (0.2126 R + 0.7152 G + 0.0722 B) / 255
//   Cb = 128 + 224 * (B' - Y') / 1.8556 / 255
//   Cr = 128 + 224 * (R' - Y') / 1.5748 / 255
constexpr std::int32_t kScale = 65536;
constexpr std::int32_t kRound = kScale / 2;
constexpr std::int32_t kYFromR = 11966;    // 0.2126 * 219 / 255 * 65536
constexpr std::int32_t kYFromG = 40254;    // 0.7152 * 219 / 255
constexpr std::int32_t kYFromB = 4064;     // 0.0722 * 219 / 255
constexpr std::int32_t kCbFromR = -6596;   // -0.2126 / 1.8556 * 224 / 255
constexpr std::int32_t kCbFromG = -22189;  // -0.7152 / 1.8556 * 224 / 255
constexpr std::int32_t kCbFromB = 28784;   //  0.5 * 224 / 255
constexpr std::int32_t kCrFromR = 28784;   //  0.5 * 224 / 255
constexpr std::int32_t kCrFromG = -26145;  // -0.7152 / 1.5748 * 224 / 255
constexpr std::int32_t kCrFromB = -2639;   // -0.0722 / 1.5748 * 224 / 255
constexpr std::int32_t kYOffset = 16;
constexpr std::int32_t kCOffset = 128;

struct Rgb {
  std::int32_t red = 0;
  std::int32_t green = 0;
  std::int32_t blue = 0;
};

constexpr Rgb split(std::uint32_t pixel) noexcept {
  constexpr std::uint32_t kByte = 0xFF;
  constexpr unsigned kRedShift = 16;
  constexpr unsigned kGreenShift = 8;
  return Rgb{.red = static_cast<std::int32_t>((pixel >> kRedShift) & kByte),
             .green = static_cast<std::int32_t>((pixel >> kGreenShift) & kByte),
             .blue = static_cast<std::int32_t>(pixel & kByte)};
}

constexpr std::byte luma(Rgb colour) noexcept {
  return static_cast<std::byte>(
      kYOffset +
      (((kYFromR * colour.red) + (kYFromG * colour.green) + (kYFromB * colour.blue) + kRound) / kScale));
}

}  // namespace

void bgra_to_nv12(std::span<const std::uint32_t> pixels, std::uint32_t width, std::uint32_t height,
                  std::span<std::byte> out) noexcept {
  const std::size_t area = static_cast<std::size_t>(width) * height;
  if (width == 0 || height == 0 || (width % 2) != 0 || (height % 2) != 0 || pixels.size() < area ||
      out.size() < nv12_bytes(width, height)) {
    return;
  }
  const std::span<std::byte> brightness = out.first(area);
  const std::span<std::byte> colour = out.subspan(area, area / 2);
  for (std::size_t row = 0; row < height; row += 2) {
    const std::span<const std::uint32_t> upper = pixels.subspan(row * width, width);
    const std::span<const std::uint32_t> lower = pixels.subspan((row + 1) * width, width);
    const std::span<std::byte> upper_y = brightness.subspan(row * width, width);
    const std::span<std::byte> lower_y = brightness.subspan((row + 1) * width, width);
    const std::span<std::byte> pairs = colour.subspan((row / 2) * width, width);
    for (std::size_t column = 0; column < width; column += 2) {
      const Rgb first = split(upper[column]);
      const Rgb second = split(upper[column + 1]);
      const Rgb third = split(lower[column]);
      const Rgb fourth = split(lower[column + 1]);
      upper_y[column] = luma(first);
      upper_y[column + 1] = luma(second);
      lower_y[column] = luma(third);
      lower_y[column + 1] = luma(fourth);
      // One colour for the block: that of its four pixels' average.
      constexpr std::int32_t kHalfOfFour = 2;
      const Rgb mean{.red = (first.red + second.red + third.red + fourth.red + kHalfOfFour) / 4,
                     .green = (first.green + second.green + third.green + fourth.green + kHalfOfFour) / 4,
                     .blue = (first.blue + second.blue + third.blue + fourth.blue + kHalfOfFour) / 4};
      pairs[column] = static_cast<std::byte>(((kCOffset * kScale) + (kCbFromR * mean.red) +
                                              (kCbFromG * mean.green) + (kCbFromB * mean.blue) + kRound) /
                                             kScale);
      pairs[column + 1] = static_cast<std::byte>(((kCOffset * kScale) + (kCrFromR * mean.red) +
                                                  (kCrFromG * mean.green) + (kCrFromB * mean.blue) + kRound) /
                                                 kScale);
    }
  }
}

}  // namespace foc::video
