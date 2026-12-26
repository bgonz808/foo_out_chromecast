// Arithmetic built more than once - for any x86 processor, and for wider instruction sets - and
// which build runs: chosen once, from what the processor reports, unless pinned (tests, tools).
// Users: the FLAC encoder's loops (core/flac/encoder.cpp), the transform of real values
// (core/dsp/fourier.cpp) and the adaptive sound shed's short analyses (core/sound/adaptive_shed.cpp).
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <numbers>
#include <vector>

// NOLINTBEGIN(cppcoreguidelines-macro-usage): attributes cannot be spelled any other way
#if defined(__clang__) && (defined(__x86_64__) || defined(__i386__)) && !defined(__arm64ec__)
#define FOC_SIMD_HAVE_VARIANTS 1
// A loop written once, in plain C++: inlined into each variant, and compiled there for its set.
#define FOC_SIMD_KERNEL __attribute__((always_inline)) inline
// A variant: the function compiled for these instruction sets, as clang's target attribute names
// them ("sse4.1", "avx2").
#define FOC_SIMD_FOR(features) __attribute__((target(features)))
#else
#define FOC_SIMD_HAVE_VARIANTS 0
#define FOC_SIMD_KERNEL inline
#endif
// NOLINTEND(cppcoreguidelines-macro-usage)

namespace foc::simd {

// The widest vector any variant works on, in bytes: AVX2's. Data that variants read whole vectors
// of is aligned to it, so that no load straddles two cache lines.
inline constexpr std::size_t kWidestVector = 32;

enum class InstructionSet : std::uint8_t { Best, Baseline, Sse41, Avx2 };

// The variants used from now on: `set` if the processor has it (else the best it has under it);
// Best, the best it has. Process-wide; for tests and tools.
void request(InstructionSet set) noexcept;

// The set the variants use: Baseline, Sse41 or Avx2.
[[nodiscard]] InstructionSet in_use() noexcept;

// An allocator whose blocks start on a kWidestVector boundary, for plain values that variants read
// whole vectors of (a vector of Doubles needs none: the type itself is aligned).
template <class T>
struct Allocator {
  using value_type = T;  // NOLINT(readability-identifier-naming): the standard's name
  Allocator() noexcept = default;
  template <class U>
  // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor,misc-explicit-constructor): allocators convert
  Allocator(const Allocator<U>& /*other*/) noexcept {}
  [[nodiscard]] T* allocate(std::size_t count) {
    if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
      throw std::bad_array_new_length();
    }
    return static_cast<T*>(::operator new(count * sizeof(T), std::align_val_t{kWidestVector}));
  }
  void deallocate(T* block, std::size_t count) noexcept {
    ::operator delete(block, count * sizeof(T), std::align_val_t{kWidestVector});
  }
  template <class U>
  bool operator==(const Allocator<U>& /*other*/) const noexcept {
    return true;
  }
};
template <class T>
using Vector = std::vector<T, Allocator<T>>;

// kWidestVector's worth of doubles, side by side, each lane its own: + - * / lane by lane, each lane
// the same as on one double - so variants of any width give the same results, to the bit. With clang,
// the compiler's own vector type, so that its arithmetic is vector instructions in every variant
// (as two halves where they are narrower), not left to the compiler to find.
struct alignas(kWidestVector) Doubles {
  static constexpr std::size_t kLanes = kWidestVector / sizeof(double);
#ifdef __clang__
  using Lanes = double __attribute__((ext_vector_type(kLanes)));
#else
  using Lanes = std::array<double, kLanes>;
#endif
  Lanes lane{};
};
static_assert(Doubles::kLanes == 4, "the shuffles below are written for four lanes");
static_assert(sizeof(Doubles) == kWidestVector);

FOC_SIMD_KERNEL Doubles splat(double value) noexcept {
  return {{value, value, value, value}};
}
// The kLanes doubles from `from` on, and to `to` on (fastest at a multiple of kWidestVector).
FOC_SIMD_KERNEL Doubles load(const double* from) noexcept {
  Doubles value;
  std::memcpy(&value.lane, from, sizeof value.lane);
  return value;
}
FOC_SIMD_KERNEL void store(const Doubles& value, double* to) noexcept {
  std::memcpy(to, &value.lane, sizeof value.lane);
}

#ifdef __clang__
FOC_SIMD_KERNEL Doubles operator+(const Doubles& left, const Doubles& right) noexcept {
  return {left.lane + right.lane};
}
FOC_SIMD_KERNEL Doubles operator-(const Doubles& left, const Doubles& right) noexcept {
  return {left.lane - right.lane};
}
FOC_SIMD_KERNEL Doubles operator*(const Doubles& left, const Doubles& right) noexcept {
  return {left.lane * right.lane};
}
FOC_SIMD_KERNEL Doubles operator/(const Doubles& left, const Doubles& right) noexcept {
  return {left.lane / right.lane};
}
// std::min's, lane by lane: `left` unless `right` is less; std::max's: `left` unless it is less.
FOC_SIMD_KERNEL Doubles lesser(const Doubles& left, const Doubles& right) noexcept {
  return {right.lane < left.lane ? right.lane : left.lane};
}
FOC_SIMD_KERNEL Doubles greater(const Doubles& left, const Doubles& right) noexcept {
  return {left.lane < right.lane ? right.lane : left.lane};
}
// Lanes picked from two vectors: {left 0, right 0, left 2, right 2}; {left 1, right 1, left 3,
// right 3}; {left 0, left 1, right 0, right 1}; {left 2, left 3, right 2, right 3}; and one backwards.
FOC_SIMD_KERNEL Doubles evens(const Doubles& left, const Doubles& right) noexcept {
  return {__builtin_shufflevector(left.lane, right.lane, 0, 4, 2, 6)};
}
FOC_SIMD_KERNEL Doubles odds(const Doubles& left, const Doubles& right) noexcept {
  return {__builtin_shufflevector(left.lane, right.lane, 1, 5, 3, 7)};
}
FOC_SIMD_KERNEL Doubles low_halves(const Doubles& left, const Doubles& right) noexcept {
  return {__builtin_shufflevector(left.lane, right.lane, 0, 1, 4, 5)};
}
FOC_SIMD_KERNEL Doubles high_halves(const Doubles& left, const Doubles& right) noexcept {
  return {__builtin_shufflevector(left.lane, right.lane, 2, 3, 6, 7)};
}
FOC_SIMD_KERNEL Doubles backwards(const Doubles& value) noexcept {
  return {__builtin_shufflevector(value.lane, value.lane, 3, 2, 1, 0)};
}
#else
FOC_SIMD_KERNEL Doubles operator+(const Doubles& left, const Doubles& right) noexcept {
  return {{left.lane[0] + right.lane[0], left.lane[1] + right.lane[1], left.lane[2] + right.lane[2],
           left.lane[3] + right.lane[3]}};
}
FOC_SIMD_KERNEL Doubles operator-(const Doubles& left, const Doubles& right) noexcept {
  return {{left.lane[0] - right.lane[0], left.lane[1] - right.lane[1], left.lane[2] - right.lane[2],
           left.lane[3] - right.lane[3]}};
}
FOC_SIMD_KERNEL Doubles operator*(const Doubles& left, const Doubles& right) noexcept {
  return {{left.lane[0] * right.lane[0], left.lane[1] * right.lane[1], left.lane[2] * right.lane[2],
           left.lane[3] * right.lane[3]}};
}
FOC_SIMD_KERNEL Doubles operator/(const Doubles& left, const Doubles& right) noexcept {
  return {{left.lane[0] / right.lane[0], left.lane[1] / right.lane[1], left.lane[2] / right.lane[2],
           left.lane[3] / right.lane[3]}};
}
FOC_SIMD_KERNEL Doubles lesser(const Doubles& left, const Doubles& right) noexcept {
  return {{right.lane[0] < left.lane[0] ? right.lane[0] : left.lane[0],
           right.lane[1] < left.lane[1] ? right.lane[1] : left.lane[1],
           right.lane[2] < left.lane[2] ? right.lane[2] : left.lane[2],
           right.lane[3] < left.lane[3] ? right.lane[3] : left.lane[3]}};
}
FOC_SIMD_KERNEL Doubles greater(const Doubles& left, const Doubles& right) noexcept {
  return {{left.lane[0] < right.lane[0] ? right.lane[0] : left.lane[0],
           left.lane[1] < right.lane[1] ? right.lane[1] : left.lane[1],
           left.lane[2] < right.lane[2] ? right.lane[2] : left.lane[2],
           left.lane[3] < right.lane[3] ? right.lane[3] : left.lane[3]}};
}
FOC_SIMD_KERNEL Doubles evens(const Doubles& left, const Doubles& right) noexcept {
  return {{left.lane[0], right.lane[0], left.lane[2], right.lane[2]}};
}
FOC_SIMD_KERNEL Doubles odds(const Doubles& left, const Doubles& right) noexcept {
  return {{left.lane[1], right.lane[1], left.lane[3], right.lane[3]}};
}
FOC_SIMD_KERNEL Doubles low_halves(const Doubles& left, const Doubles& right) noexcept {
  return {{left.lane[0], left.lane[1], right.lane[0], right.lane[1]}};
}
FOC_SIMD_KERNEL Doubles high_halves(const Doubles& left, const Doubles& right) noexcept {
  return {{left.lane[2], left.lane[3], right.lane[2], right.lane[3]}};
}
FOC_SIMD_KERNEL Doubles backwards(const Doubles& value) noexcept {
  return {{value.lane[3], value.lane[2], value.lane[1], value.lane[0]}};
}
#endif

// 2 to the power of each lane (from -1022 to 1023; past those, the nearest end), to within a few
// units in the last place: the power's nearest whole number into the exponent, the fraction left (a
// half each way at most) through the series of e^(f ln 2) to its 13th term (what is left out, under
// 1e-17 of the result).
FOC_SIMD_KERNEL Doubles exp2(const Doubles& power) noexcept {
  constexpr double kLowest = -1022.0;
  constexpr double kHighest = 1023.0;
  constexpr double kRounder = 0x1.8p52;  // added and taken away: the nearest whole number
  constexpr std::int64_t kBias = 1023;   // of a double's exponent
  constexpr int kExponentShift = 52;
  // (ln 2)^k / k!, rounded to the nearest double.
  constexpr std::array<double, 14> kSeries{
      0x1.0000000000000p+0,  std::numbers::ln2,     0x1.ebfbdff82c58fp-3,  0x1.c6b08d704a0c0p-5,
      0x1.3b2ab6fba4e77p-7,  0x1.5d87fe78a6731p-10, 0x1.430912f86c787p-13, 0x1.ffcbfc588b0c7p-17,
      0x1.62c0223a5c824p-20, 0x1.b5253d395e7c4p-24, 0x1.e4cf5158b8ecap-28, 0x1.e8cac7351bb25p-32,
      0x1.c3bd650fc2986p-36, 0x1.816193166d0f9p-40};
  const Doubles clamped = lesser(greater(power, splat(kLowest)), splat(kHighest));
  const Doubles rounded = clamped + splat(kRounder);
  const Doubles fraction = clamped - (rounded - splat(kRounder));
  Doubles series = splat(kSeries.back());
  for (std::size_t term = kSeries.size() - 1; term-- > 0;) {
    series = (series * fraction) + splat(kSeries.at(term));
  }
#ifdef __clang__
  using Wholes = std::int64_t __attribute__((ext_vector_type(Doubles::kLanes)));
  const Wholes whole = std::bit_cast<Wholes>(rounded.lane) - std::bit_cast<Wholes>(splat(kRounder).lane);
  const Doubles scale{std::bit_cast<Doubles::Lanes>((whole + kBias) << kExponentShift)};
#else
  Doubles scale;
  for (std::size_t lane = 0; lane < Doubles::kLanes; ++lane) {
    const std::int64_t whole =
        std::bit_cast<std::int64_t>(rounded.lane[lane]) - std::bit_cast<std::int64_t>(kRounder);
    scale.lane[lane] = std::bit_cast<double>((whole + kBias) << kExponentShift);
  }
#endif
  return series * scale;
}

// Four vectors turned over: lane l of vector v becomes lane v of vector l.
FOC_SIMD_KERNEL std::array<Doubles, 4> turned_over(const std::array<Doubles, 4>& rows) noexcept {
  const Doubles first = evens(rows[0], rows[1]);
  const Doubles second = odds(rows[0], rows[1]);
  const Doubles third = evens(rows[2], rows[3]);
  const Doubles fourth = odds(rows[2], rows[3]);
  return {low_halves(first, third), low_halves(second, fourth), high_halves(first, third),
          high_halves(second, fourth)};
}

}  // namespace foc::simd
