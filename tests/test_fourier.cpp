// The transform of real values done at half the length (core/dsp/fourier.h) agrees with the plain
// transform, bin for bin, at every length the adaptive shed uses and the smallest; done a vector at
// a time, in every build, it is the same as one at a time, to the bit, as is the one done in lanes
// (core/dsp/fourier_lanes.h).
#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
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

bool same_bits(std::complex<double> left, std::complex<double> right) {
  return same_bits(left.real(), right.real()) && same_bits(left.imag(), right.imag());
}

std::vector<double> some_values(std::size_t count, std::uint32_t& state) {
  std::vector<double> values(count);
  for (double& value : values) {
    state = (state * 1664525U) + 1013904223U;
    value = static_cast<double>(state >> 8U) - static_cast<double>(1U << 23U);
  }
  return values;
}

// The packed transform of `values` one value at a time, from `fourier`'s own tables, in place: as
// RealFourier did it before it was done a vector at a time.
void butterflies(const foc::dsp::RealFourier& fourier, std::vector<std::complex<double>>& work) {
  const std::size_t half = work.size();
  for (std::size_t index = 0; index < fourier.swaps().size(); index += 2) {
    std::swap(work.at(fourier.swaps()[index]), work.at(fourier.swaps()[index + 1]));
  }
  for (std::size_t length = 2; length <= half; length *= 2) {
    for (std::size_t start = 0; start < half; start += length) {
      for (std::size_t index = 0; index < length / 2; ++index) {
        const std::complex<double> turn = fourier.half_turns()[index * (half / length)];
        std::complex<double>& low = work.at(start + index);
        std::complex<double>& high = work.at(start + index + (length / 2));
        const double real = (high.real() * turn.real()) - (high.imag() * turn.imag());
        const double imag = (high.real() * turn.imag()) + (high.imag() * turn.real());
        const double even_real = low.real();
        const double even_imag = low.imag();
        low = {even_real + real, even_imag + imag};
        high = {even_real - real, even_imag - imag};
      }
    }
  }
}

std::vector<std::complex<double>> one_at_a_time(const foc::dsp::RealFourier& fourier,
                                                const std::vector<double>& values) {
  const std::size_t half = fourier.length() / 2;
  std::vector<std::complex<double>> work(half);
  for (std::size_t index = 0; index < half; ++index) {
    work.at(index) = {values.at(2 * index), values.at((2 * index) + 1)};
  }
  butterflies(fourier, work);
  std::vector<std::complex<double>> bins(half + 1);
  bins.front() = {work.front().real() + work.front().imag(), 0.0};
  bins.back() = {work.front().real() - work.front().imag(), 0.0};
  constexpr double kHalf = 0.5;
  for (std::size_t bin = 1; bin < half; ++bin) {
    const std::complex<double> here = work.at(bin);
    const std::complex<double> there = work.at(half - bin);
    const double even_real = kHalf * (here.real() + there.real());
    const double even_imag = kHalf * (here.imag() - there.imag());
    const double odd_real = kHalf * (here.imag() + there.imag());
    const double odd_imag = -kHalf * (here.real() - there.real());
    const std::complex<double> turn = fourier.turns()[bin];
    bins.at(bin) = {even_real + ((odd_real * turn.real()) - (odd_imag * turn.imag())),
                    even_imag + ((odd_real * turn.imag()) + (odd_imag * turn.real()))};
  }
  return bins;
}

// Whether RealFourier's bins of some values of `length`, all of them and some of the first, are the
// same as one at a time's, to the bit, and none past those asked for is written.
bool vector_at_a_time_matches(std::size_t length, std::uint32_t& state) {
  foc::dsp::RealFourier fourier(length);
  const std::vector<double> values = some_values(length, state);
  const std::vector<std::complex<double>> expected = one_at_a_time(fourier, values);
  bool same = true;
  for (const std::size_t count :
       {(length / 2) + 1, length / 2, std::size_t{33}, std::size_t{5}, std::size_t{1}}) {
    if (count > (length / 2) + 1) {
      continue;
    }
    const std::complex<double> untouched{-7.0, 7.0};
    std::vector<std::complex<double>> bins(count + 1, untouched);
    fourier.transform(values, std::span(bins).first(count));
    for (std::size_t bin = 0; bin < count; ++bin) {
      same = same && same_bits(bins.at(bin), expected.at(bin));
    }
    same = same && same_bits(bins.back(), untouched);
  }
  return same;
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
      real.at(index).lane[lane] = values.at(lane).at(2 * index);
      imag.at(index).lane[lane] = values.at(lane).at((2 * index) + 1);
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
      same = same && same_bits(out_real.at(bin).lane[lane], bins.at(bin).real()) &&
             same_bits(out_imag.at(bin).lane[lane], bins.at(bin).imag());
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

FOC_TEST(a_transform_done_a_vector_at_a_time_is_the_same_as_one_at_a_time_to_the_bit) {
  // (Under RealFourier::kPlanar, one at a time itself; from it, the four blocks.)
  bool same = true;
  std::uint32_t state = 17;
  for (const foc::simd::InstructionSet set :
       {foc::simd::InstructionSet::Baseline, foc::simd::InstructionSet::Best}) {
    foc::simd::request(set);
    for (std::size_t length = 4; length <= 4096; length *= 2) {
      same = same && vector_at_a_time_matches(length, state);
    }
  }
  foc::simd::request(foc::simd::InstructionSet::Best);
  FOC_CHECK(same);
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
