#include "nv12.h"

#include <Windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// The AVX2 version is built where the compiler can target it on its own (x86 and x64;
// not ARM64EC, whose x64 compatibility stops short of AVX).
// NOLINTBEGIN(cppcoreguidelines-macro-usage): attributes cannot be spelled any other way
#if defined(__clang__) && (defined(__x86_64__) || defined(__i386__)) && !defined(__arm64ec__)
#include <immintrin.h>
#define FOC_NV12_HAVE_AVX2 1
#define FOC_NV12_AVX2 __attribute__((target("avx2")))
#define FOC_NV12_SSE41 __attribute__((target("sse4.1")))
#else
#define FOC_NV12_HAVE_AVX2 0
#endif
// NOLINTEND(cppcoreguidelines-macro-usage)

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

// Two rows, columns [from, to): their brightness, and the colour of each 2x2 block.
struct Rows {
  std::span<const std::uint32_t> upper;
  std::span<const std::uint32_t> lower;
  std::span<std::byte> upper_y;
  std::span<std::byte> lower_y;
  std::span<std::byte> pairs;
};

void rows_plain(const Rows& rows, std::size_t from, std::size_t to) noexcept {
  for (std::size_t column = from; column < to; column += 2) {
    const Rgb first = split(rows.upper[column]);
    const Rgb second = split(rows.upper[column + 1]);
    const Rgb third = split(rows.lower[column]);
    const Rgb fourth = split(rows.lower[column + 1]);
    rows.upper_y[column] = luma(first);
    rows.upper_y[column + 1] = luma(second);
    rows.lower_y[column] = luma(third);
    rows.lower_y[column + 1] = luma(fourth);
    // One colour for the block: that of its four pixels' average.
    constexpr std::int32_t kHalfOfFour = 2;
    const Rgb mean{.red = (first.red + second.red + third.red + fourth.red + kHalfOfFour) / 4,
                   .green = (first.green + second.green + third.green + fourth.green + kHalfOfFour) / 4,
                   .blue = (first.blue + second.blue + third.blue + fourth.blue + kHalfOfFour) / 4};
    rows.pairs[column] = static_cast<std::byte>(((kCOffset * kScale) + (kCbFromR * mean.red) +
                                                 (kCbFromG * mean.green) + (kCbFromB * mean.blue) + kRound) /
                                                kScale);
    rows.pairs[column + 1] =
        static_cast<std::byte>(((kCOffset * kScale) + (kCrFromR * mean.red) + (kCrFromG * mean.green) +
                                (kCrFromB * mean.blue) + kRound) /
                               kScale);
  }
}

#if FOC_NV12_HAVE_AVX2
// 16 pixels of two rows at a time, eight to a register. The same sums as the plain
// version: every one is non-negative (the colour ones by the 128 added first), so
// shifting by 16 is the plain version's division by 65536.
// NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic,portability-simd-intrinsics)
FOC_NV12_AVX2 __m256i channel(__m256i pixels, int shift) noexcept {
  constexpr int kByte = 0xFF;
  return _mm256_and_si256(_mm256_srli_epi32(pixels, shift), _mm256_set1_epi32(kByte));
}

FOC_NV12_AVX2 __m256i luma8(__m256i pixels) noexcept {
  constexpr int kRed = 16;
  constexpr int kGreen = 8;
  constexpr int kShift = 16;
  const __m256i sum = _mm256_add_epi32(
      _mm256_add_epi32(_mm256_mullo_epi32(channel(pixels, kRed), _mm256_set1_epi32(kYFromR)),
                       _mm256_mullo_epi32(channel(pixels, kGreen), _mm256_set1_epi32(kYFromG))),
      _mm256_add_epi32(_mm256_mullo_epi32(channel(pixels, 0), _mm256_set1_epi32(kYFromB)),
                       _mm256_set1_epi32(kRound)));
  return _mm256_add_epi32(_mm256_srli_epi32(sum, kShift), _mm256_set1_epi32(kYOffset));
}

// Sixteen 32-bit values (eight in each register, in order) as sixteen bytes.
FOC_NV12_AVX2 void store_bytes(__m256i first, __m256i second, std::byte* out) noexcept {
  constexpr int kInOrder = 0xD8;    // 64-bit parts 0, 2, 1, 3
  constexpr int kLowHalves = 0x08;  // parts 0 and 2 into the low 128 bits
  const __m256i words = _mm256_permute4x64_epi64(_mm256_packus_epi32(first, second), kInOrder);
  const __m256i bytes = _mm256_permute4x64_epi64(_mm256_packus_epi16(words, words), kLowHalves);
  _mm_storeu_si128(reinterpret_cast<__m128i*>(out), _mm256_castsi256_si128(bytes));
}

// One channel of eight 2x2 blocks: the average of each block's four pixels.
FOC_NV12_AVX2 __m256i block_means(__m256i upper_first, __m256i upper_second, __m256i lower_first,
                                  __m256i lower_second, int shift) noexcept {
  constexpr int kInOrder = 0xD8;
  const __m256i first = _mm256_add_epi32(channel(upper_first, shift), channel(lower_first, shift));
  const __m256i second = _mm256_add_epi32(channel(upper_second, shift), channel(lower_second, shift));
  const __m256i sums = _mm256_permute4x64_epi64(_mm256_hadd_epi32(first, second), kInOrder);
  return _mm256_srli_epi32(_mm256_add_epi32(sums, _mm256_set1_epi32(2)), 2);
}

FOC_NV12_AVX2 __m256i colour8(__m256i red, __m256i green, __m256i blue, std::int32_t from_red,
                              std::int32_t from_green, std::int32_t from_blue) noexcept {
  constexpr int kShift = 16;
  const __m256i sum =
      _mm256_add_epi32(_mm256_add_epi32(_mm256_mullo_epi32(red, _mm256_set1_epi32(from_red)),
                                        _mm256_mullo_epi32(green, _mm256_set1_epi32(from_green))),
                       _mm256_add_epi32(_mm256_mullo_epi32(blue, _mm256_set1_epi32(from_blue)),
                                        _mm256_set1_epi32((kCOffset * kScale) + kRound)));
  return _mm256_srai_epi32(sum, kShift);
}

// Columns [0, to), `to` a multiple of 16.
FOC_NV12_AVX2 void rows_avx2(const Rows& rows, std::size_t to) noexcept {
  constexpr std::size_t kStep = 16;
  constexpr std::size_t kHalf = 8;
  constexpr int kRed = 16;
  constexpr int kGreen = 8;
  constexpr int kCrShift = 8;
  constexpr int kLowHalves = 0x08;
  for (std::size_t column = 0; column < to; column += kStep) {
    const auto* upper = reinterpret_cast<const __m256i*>(rows.upper.data() + column);
    const auto* lower = reinterpret_cast<const __m256i*>(rows.lower.data() + column);
    const __m256i upper_first = _mm256_loadu_si256(upper);
    const __m256i upper_second =
        _mm256_loadu_si256(reinterpret_cast<const __m256i*>(rows.upper.data() + column + kHalf));
    const __m256i lower_first = _mm256_loadu_si256(lower);
    const __m256i lower_second =
        _mm256_loadu_si256(reinterpret_cast<const __m256i*>(rows.lower.data() + column + kHalf));
    store_bytes(luma8(upper_first), luma8(upper_second), rows.upper_y.data() + column);
    store_bytes(luma8(lower_first), luma8(lower_second), rows.lower_y.data() + column);
    const __m256i red = block_means(upper_first, upper_second, lower_first, lower_second, kRed);
    const __m256i green = block_means(upper_first, upper_second, lower_first, lower_second, kGreen);
    const __m256i blue = block_means(upper_first, upper_second, lower_first, lower_second, 0);
    const __m256i blue_side = colour8(red, green, blue, kCbFromR, kCbFromG, kCbFromB);
    const __m256i red_side = colour8(red, green, blue, kCrFromR, kCrFromG, kCrFromB);
    // Each block's two colour bytes side by side: blue side first, red side second.
    const __m256i both = _mm256_or_si256(blue_side, _mm256_slli_epi32(red_side, kCrShift));
    const __m256i words = _mm256_permute4x64_epi64(_mm256_packus_epi32(both, both), kLowHalves);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(rows.pairs.data() + column), _mm256_castsi256_si128(words));
  }
}
// NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic,portability-simd-intrinsics)

// The same, 8 pixels of two rows at a time, four to a register (SSE4.1 adds the 32-bit
// multiply and pack this needs). Columns [0, to), `to` a multiple of 8.
// NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic,portability-simd-intrinsics)
FOC_NV12_SSE41 __m128i channel4(__m128i pixels, int shift) noexcept {
  constexpr int kByte = 0xFF;
  return _mm_and_si128(_mm_srli_epi32(pixels, shift), _mm_set1_epi32(kByte));
}

FOC_NV12_SSE41 __m128i luma4(__m128i pixels) noexcept {
  constexpr int kRed = 16;
  constexpr int kGreen = 8;
  constexpr int kShift = 16;
  const __m128i sum = _mm_add_epi32(
      _mm_add_epi32(_mm_mullo_epi32(channel4(pixels, kRed), _mm_set1_epi32(kYFromR)),
                    _mm_mullo_epi32(channel4(pixels, kGreen), _mm_set1_epi32(kYFromG))),
      _mm_add_epi32(_mm_mullo_epi32(channel4(pixels, 0), _mm_set1_epi32(kYFromB)), _mm_set1_epi32(kRound)));
  return _mm_add_epi32(_mm_srli_epi32(sum, kShift), _mm_set1_epi32(kYOffset));
}

FOC_NV12_SSE41 __m128i block_means4(__m128i upper_first, __m128i upper_second, __m128i lower_first,
                                    __m128i lower_second, int shift) noexcept {
  const __m128i first = _mm_add_epi32(channel4(upper_first, shift), channel4(lower_first, shift));
  const __m128i second = _mm_add_epi32(channel4(upper_second, shift), channel4(lower_second, shift));
  return _mm_srli_epi32(_mm_add_epi32(_mm_hadd_epi32(first, second), _mm_set1_epi32(2)), 2);
}

FOC_NV12_SSE41 __m128i colour4(__m128i red, __m128i green, __m128i blue, std::int32_t from_red,
                               std::int32_t from_green, std::int32_t from_blue) noexcept {
  constexpr int kShift = 16;
  const __m128i sum = _mm_add_epi32(_mm_add_epi32(_mm_mullo_epi32(red, _mm_set1_epi32(from_red)),
                                                  _mm_mullo_epi32(green, _mm_set1_epi32(from_green))),
                                    _mm_add_epi32(_mm_mullo_epi32(blue, _mm_set1_epi32(from_blue)),
                                                  _mm_set1_epi32((kCOffset * kScale) + kRound)));
  return _mm_srai_epi32(sum, kShift);
}

FOC_NV12_SSE41 void store8(__m128i first, __m128i second, std::byte* out) noexcept {
  const __m128i words = _mm_packus_epi32(first, second);
  _mm_storel_epi64(reinterpret_cast<__m128i*>(out), _mm_packus_epi16(words, words));
}

FOC_NV12_SSE41 void rows_sse41(const Rows& rows, std::size_t to) noexcept {
  constexpr std::size_t kStep = 8;
  constexpr std::size_t kHalf = 4;
  constexpr int kRed = 16;
  constexpr int kGreen = 8;
  constexpr int kCrShift = 8;
  for (std::size_t column = 0; column < to; column += kStep) {
    const __m128i upper_first = _mm_loadu_si128(reinterpret_cast<const __m128i*>(rows.upper.data() + column));
    const __m128i upper_second =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(rows.upper.data() + column + kHalf));
    const __m128i lower_first = _mm_loadu_si128(reinterpret_cast<const __m128i*>(rows.lower.data() + column));
    const __m128i lower_second =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(rows.lower.data() + column + kHalf));
    store8(luma4(upper_first), luma4(upper_second), rows.upper_y.data() + column);
    store8(luma4(lower_first), luma4(lower_second), rows.lower_y.data() + column);
    const __m128i red = block_means4(upper_first, upper_second, lower_first, lower_second, kRed);
    const __m128i green = block_means4(upper_first, upper_second, lower_first, lower_second, kGreen);
    const __m128i blue = block_means4(upper_first, upper_second, lower_first, lower_second, 0);
    const __m128i both =
        _mm_or_si128(colour4(red, green, blue, kCbFromR, kCbFromG, kCbFromB),
                     _mm_slli_epi32(colour4(red, green, blue, kCrFromR, kCrFromG, kCrFromB), kCrShift));
    _mm_storel_epi64(reinterpret_cast<__m128i*>(rows.pairs.data() + column), _mm_packus_epi32(both, both));
  }
}
// NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic,portability-simd-intrinsics)
#endif

// The best version this processor has, at most `wanted`.
Nv12Path usable(Nv12Path wanted) noexcept {
#if FOC_NV12_HAVE_AVX2
  static const bool has_avx2 = IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE) != FALSE;
  static const bool has_sse41 = IsProcessorFeaturePresent(PF_SSE4_1_INSTRUCTIONS_AVAILABLE) != FALSE;
  if (wanted == Nv12Path::Avx2 && has_avx2) {
    return Nv12Path::Avx2;
  }
  if (wanted != Nv12Path::Plain && has_sse41) {
    return Nv12Path::Sse41;
  }
#else
  (void)wanted;
#endif
  return Nv12Path::Plain;
}

void convert(std::span<const std::uint32_t> pixels, std::uint32_t width, std::uint32_t height,
             std::span<std::byte> out, Nv12Path path) noexcept {
  const std::size_t area = static_cast<std::size_t>(width) * height;
  if (width == 0 || height == 0 || (width % 2) != 0 || (height % 2) != 0 || pixels.size() < area ||
      out.size() < nv12_bytes(width, height)) {
    return;
  }
  const std::span<std::byte> brightness = out.first(area);
  const std::span<std::byte> colour = out.subspan(area, area / 2);
  constexpr std::size_t kAvx2Step = 16;
  constexpr std::size_t kSse41Step = 8;
  std::size_t step = 0;
  if (path == Nv12Path::Avx2) {
    step = kAvx2Step;
  } else if (path == Nv12Path::Sse41) {
    step = kSse41Step;
  }
  const std::size_t vector_end = step == 0 ? 0 : (width / step) * step;
  for (std::size_t row = 0; row < height; row += 2) {
    const Rows rows{.upper = pixels.subspan(row * width, width),
                    .lower = pixels.subspan((row + 1) * width, width),
                    .upper_y = brightness.subspan(row * width, width),
                    .lower_y = brightness.subspan((row + 1) * width, width),
                    .pairs = colour.subspan((row / 2) * width, width)};
#if FOC_NV12_HAVE_AVX2
    if (path == Nv12Path::Avx2) {
      rows_avx2(rows, vector_end);
    } else if (path == Nv12Path::Sse41) {
      rows_sse41(rows, vector_end);
    }
#endif
    rows_plain(rows, vector_end, width);
  }
}

}  // namespace

void black_picture(Depth depth, std::uint32_t width, std::uint32_t height, std::vector<std::byte>& out) {
  out.resize(picture_bytes(depth, width, height));
  const std::size_t area = static_cast<std::size_t>(width) * height;
  if (depth == Depth::Eight) {
    constexpr std::byte kBlackLuma{16};
    constexpr std::byte kNoColour{128};
    const auto split = out.begin() + static_cast<std::ptrdiff_t>(std::min(area, out.size()));
    std::fill(out.begin(), split, kBlackLuma);
    std::fill(split, out.end(), kNoColour);
    return;
  }
  // P010: each sample a 16-bit word, its 10 bits at the top (the code x 64), low byte first.
  constexpr std::uint16_t kTopShift = 6;
  constexpr std::uint16_t kBlackLuma = 64U << kTopShift;  // 0x1000
  constexpr std::uint16_t kNoColour = 512U << kTopShift;  // 0x8000
  constexpr unsigned kByte = 8;
  constexpr unsigned kLow = 0xFF;
  for (std::size_t at = 0; at + 1 < out.size(); at += 2) {
    const std::uint16_t value = at < area * 2 ? kBlackLuma : kNoColour;
    out[at] = static_cast<std::byte>(value & kLow);
    out[at + 1] = static_cast<std::byte>(value >> kByte);
  }
}

void bgra_to_nv12(std::span<const std::uint32_t> pixels, std::uint32_t width, std::uint32_t height,
                  std::span<std::byte> out) noexcept {
  convert(pixels, width, height, out, nv12_best_path());
}

void bgra_to_nv12_with(Nv12Path path, std::span<const std::uint32_t> pixels, std::uint32_t width,
                       std::uint32_t height, std::span<std::byte> out) noexcept {
  convert(pixels, width, height, out, usable(path));
}

Nv12Path nv12_best_path() noexcept {
  return usable(Nv12Path::Avx2);
}

}  // namespace foc::video
