// Arithmetic built more than once - for any x86 processor, and for wider instruction sets - and
// which build runs: chosen once, from what the processor reports, unless pinned (tests, tools).
// Users: the FLAC encoder's loops (core/flac/encoder.cpp) and the adaptive sound shed's short
// analyses (core/sound/adaptive_shed.cpp).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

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

// kWidestVector's worth of doubles, side by side, each lane its own: + - * / lane by lane, each lane
// the same as on one double - so variants of any width give the same results, to the bit.
struct alignas(kWidestVector) Doubles {
  static constexpr std::size_t kLanes = kWidestVector / sizeof(double);
  std::array<double, kLanes> lane{};
};
static_assert(Doubles::kLanes == 4, "the operators below are written out for four lanes");

FOC_SIMD_KERNEL Doubles splat(double value) noexcept {
  return {{value, value, value, value}};
}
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
// std::min's, lane by lane: `left` unless `right` is less.
FOC_SIMD_KERNEL Doubles lesser(const Doubles& left, const Doubles& right) noexcept {
  return {{right.lane[0] < left.lane[0] ? right.lane[0] : left.lane[0],
           right.lane[1] < left.lane[1] ? right.lane[1] : left.lane[1],
           right.lane[2] < left.lane[2] ? right.lane[2] : left.lane[2],
           right.lane[3] < left.lane[3] ? right.lane[3] : left.lane[3]}};
}

}  // namespace foc::simd
