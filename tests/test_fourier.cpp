// The transform of real values done at half the length (core/dsp/fourier.h) agrees with the plain
// transform, bin for bin, at every length the adaptive shed uses and the smallest.
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/dsp/fourier.h"
#include "testing.h"

namespace {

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

}  // namespace
