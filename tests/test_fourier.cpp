// The transform of real values done at half the length (core/dsp/fourier.h) agrees with the plain
// transform, bin for bin, at every length the adaptive shed uses and the smallest; and done in lanes
// (core/dsp/fourier_lanes.h), in every build, it is the same as one at a time, to the bit.
#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/dsp/fourier.h"
#include "core/dsp/fourier_lanes.h"
#include "core/simd/simd.h"
#include "testing.h"

namespace {

using foc::simd::Doubles;
constexpr std::size_t kLanes = Doubles::kLanes;

// The transform in lanes of `real` and `imag` (packed as RealFourier packs), its bins 1 to
// length/2 - 1 into `out_real` and `out_imag`.
void lanes_bins(const foc::dsp::RealFourier& fourier, std::vector<Doubles>& real, std::vector<Doubles>& imag,
                std::vector<Doubles>& out_real, std::vector<Doubles>& out_imag) noexcept {
  foc::dsp::half_transform_lanes(fourier, real.data(), imag.data());
  for (std::size_t bin = 1; bin < fourier.length() / 2; ++bin) {
    foc::dsp::bin_lanes(fourier, real.data(), imag.data(), bin, out_real.at(bin), out_imag.at(bin));
  }
}
#if FOC_SIMD_HAVE_VARIANTS
FOC_SIMD_FOR("avx2")
void lanes_bins_avx2(const foc::dsp::RealFourier& fourier, std::vector<Doubles>& real,
                     std::vector<Doubles>& imag, std::vector<Doubles>& out_real,
                     std::vector<Doubles>& out_imag) noexcept {
  foc::dsp::half_transform_lanes(fourier, real.data(), imag.data());
  for (std::size_t bin = 1; bin < fourier.length() / 2; ++bin) {
    foc::dsp::bin_lanes(fourier, real.data(), imag.data(), bin, out_real.at(bin), out_imag.at(bin));
  }
}
#endif

bool same_bits(double left, double right) {
  return std::bit_cast<std::uint64_t>(left) == std::bit_cast<std::uint64_t>(right);
}

// Whether the transform in lanes (the widest build, if `widest` and the processor has it) of
// kLanes sets of `length` values gives each set's bins as RealFourier does, to the bit.
bool lanes_match(std::size_t length, bool widest, std::uint32_t& state) {
  foc::dsp::RealFourier fourier(length);
  std::vector<std::vector<double>> values(kLanes, std::vector<double>(length));
  std::vector<Doubles> real(length / 2);
  std::vector<Doubles> imag(length / 2);
  for (std::size_t lane = 0; lane < kLanes; ++lane) {
    for (std::size_t index = 0; index < length; ++index) {
      state = (state * 1664525U) + 1013904223U;
      values.at(lane).at(index) = static_cast<double>(state >> 8U) - static_cast<double>(1U << 23U);
    }
    for (std::size_t index = 0; index < length / 2; ++index) {
      real.at(index).lane.at(lane) = values.at(lane).at(2 * index);
      imag.at(index).lane.at(lane) = values.at(lane).at((2 * index) + 1);
    }
  }
  std::vector<Doubles> out_real(length / 2);
  std::vector<Doubles> out_imag(length / 2);
#if FOC_SIMD_HAVE_VARIANTS
  if (widest && foc::simd::in_use() == foc::simd::InstructionSet::Avx2) {
    lanes_bins_avx2(fourier, real, imag, out_real, out_imag);
  } else {
    lanes_bins(fourier, real, imag, out_real, out_imag);
  }
#else
  (void)widest;
  lanes_bins(fourier, real, imag, out_real, out_imag);
#endif
  bool same = true;
  std::vector<std::complex<double>> bins((length / 2) + 1);
  for (std::size_t lane = 0; lane < kLanes; ++lane) {
    fourier.transform(values.at(lane), bins);
    for (std::size_t bin = 1; bin < length / 2; ++bin) {
      same = same && same_bits(out_real.at(bin).lane.at(lane), bins.at(bin).real()) &&
             same_bits(out_imag.at(bin).lane.at(lane), bins.at(bin).imag());
    }
  }
  return same;
}

FOC_TEST(a_real_transform_at_half_the_length_agrees_with_the_plain_one) {
  bool agree = true;
  std::uint32_t state = 5;
  for (const std::size_t length :
       {std::size_t{4}, std::size_t{32}, std::size_t{64}, std::size_t{1024}, std::size_t{4096}}) {
    std::vector<double> values(length);
    std::vector<std::complex<double>> plain(length);
    for (std::size_t index = 0; index < length; ++index) {
      state = (state * 1664525U) + 1013904223U;
      values.at(index) = static_cast<double>(state >> 8U) - static_cast<double>(1U << 23U);
      plain.at(index) = values.at(index);
    }
    foc::dsp::fourier_transform(plain);
    foc::dsp::RealFourier real(length);
    std::vector<std::complex<double>> bins((length / 2) + 1);
    real.transform(values, bins);
    real.transform(values, bins);  // (again: nothing carried from one to the next)
    double largest = 0.0;
    for (const std::complex<double>& bin : plain) {
      largest = std::max(largest, std::abs(bin));
    }
    for (std::size_t bin = 0; bin <= length / 2; ++bin) {
      agree = agree && std::abs(bins.at(bin) - plain.at(bin)) <= 1e-12 * largest;
    }
  }
  FOC_CHECK(agree);
}

FOC_TEST(a_transform_in_lanes_is_the_same_as_one_at_a_time_to_the_bit) {
  bool same = true;
  std::uint32_t state = 11;
  for (const bool widest : {false, true}) {
    for (const std::size_t length : {std::size_t{4}, std::size_t{32}, std::size_t{64}, std::size_t{1024}}) {
      same = same && lanes_match(length, widest, state);
    }
  }
  FOC_CHECK(same);
}

}  // namespace
