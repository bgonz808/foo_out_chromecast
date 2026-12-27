#include "core/sound/bit_shed.h"

#include <algorithm>
#include <bit>
#include <utility>

namespace foc::sound {
namespace {

constexpr std::uint64_t kSeed = 0x2545F4914F6CDD1DULL;

}  // namespace

BitShed::BitShed(unsigned bits_per_sample, unsigned keep) noexcept
    : state_(kSeed),
      bits_(bits_per_sample),
      shift_(keep == 0 || keep >= bits_per_sample ? 0 : bits_per_sample - std::max(keep, kLeastKept)) {}

std::uint64_t BitShed::next() noexcept {
  constexpr std::uint64_t kGolden = 0x9E3779B97F4A7C15ULL;
  constexpr std::uint64_t kFirst = 0xBF58476D1CE4E5B9ULL;
  constexpr std::uint64_t kSecond = 0x94D049BB133111EBULL;
  constexpr unsigned kOne = 30;
  constexpr unsigned kTwo = 27;
  constexpr unsigned kThree = 31;
  state_ += kGolden;
  std::uint64_t mixed = state_;
  mixed = (mixed ^ (mixed >> kOne)) * kFirst;
  mixed = (mixed ^ (mixed >> kTwo)) * kSecond;
  return mixed ^ (mixed >> kThree);
}

bool BitShed::apply(std::span<std::vector<std::int32_t>> channels, std::size_t frames) noexcept {
  if (shift_ == 0 || frames == 0) {
    return false;
  }
  // The block's own depth: low bits zero in every sample are not there to lose.
  std::uint32_t any = 0;
  for (const std::vector<std::int32_t>& samples : channels) {
    for (const std::int32_t sample : std::span(samples).first(frames)) {
      any |= static_cast<std::uint32_t>(sample);
    }
  }
  zero_before_ = any == 0 ? bits_ : static_cast<unsigned>(std::countr_zero(any));
  if (any == 0 || std::cmp_greater_equal(std::countr_zero(any), shift_)) {
    return false;
  }
  constexpr unsigned kHalfWord = 32;
  const std::uint32_t step_bits = std::uint32_t{1} << shift_;
  const std::uint32_t top_bit = std::uint32_t{1} << (bits_ - 1);
  const auto step = static_cast<std::int32_t>(step_bits);
  const auto mask = static_cast<std::uint64_t>(step_bits - 1);
  const auto lowest = static_cast<std::int32_t>(~(top_bit - 1));  // (two's complement: -top_bit)
  const auto highest = static_cast<std::int32_t>(top_bit - step_bits);
  const std::int32_t half = step / 2;
  for (std::vector<std::int32_t>& samples : channels) {
    for (std::int32_t& sample : std::span(samples).first(frames)) {
      const std::uint64_t random = next();
      const auto up = static_cast<std::int32_t>(random & mask);
      const auto down = static_cast<std::int32_t>((random >> kHalfWord) & mask);
      // Dithered (triangular, under a step either way) and rounded to the nearest kept step: the
      // low bits cleared - two's complement, so downward for negative values too.
      const std::int32_t rounded =
          (sample + up - down + half) & -step;  // NOLINT(bugprone-signed-bitwise): a mask of whole steps
      sample = std::clamp(rounded, lowest, highest);
    }
  }
  return true;
}

}  // namespace foc::sound
