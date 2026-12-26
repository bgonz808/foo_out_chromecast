#include "core/dsp/fourier.h"

#include <cstddef>
#include <numbers>
#include <utility>

namespace foc::dsp {
namespace {

constexpr double kTurn = 2.0 * std::numbers::pi;  // a full turn, in radians

// Reorders `values` so that each sits at the position whose number is its own with
// the bits reversed: the first step of the transform below.
void reverse_bit_order(std::span<std::complex<double>> values) noexcept {
  const std::size_t count = values.size();
  std::size_t reversed = 0;
  for (std::size_t index = 1; index < count; ++index) {
    std::size_t bit = count / 2;
    while ((reversed & bit) != 0) {
      reversed ^= bit;
      bit /= 2;
    }
    reversed ^= bit;
    if (index < reversed) {
      std::swap(values[index], values[reversed]);
    }
  }
}

}  // namespace

void fourier_transform(std::span<std::complex<double>> values) noexcept {
  const std::size_t count = values.size();
  reverse_bit_order(values);
  for (std::size_t length = 2; length <= count; length *= 2) {
    const std::complex<double> step = std::polar(1.0, (-kTurn) / static_cast<double>(length));
    for (std::size_t start = 0; start < count; start += length) {
      std::complex<double> twist = 1.0;
      for (std::size_t index = 0; index < length / 2; ++index) {
        const std::complex<double> even = values[start + index];
        const std::complex<double> odd = values[start + index + (length / 2)] * twist;
        values[start + index] = even + odd;
        values[start + index + (length / 2)] = even - odd;
        twist *= step;
      }
    }
  }
}

RealFourier::RealFourier(std::size_t length) : length_(length) {
  const std::size_t half = length / 2;
  std::size_t reversed = 0;
  for (std::size_t index = 1; index < half; ++index) {
    std::size_t bit = half / 2;
    while ((reversed & bit) != 0) {
      reversed ^= bit;
      bit /= 2;
    }
    reversed ^= bit;
    if (index < reversed) {
      swaps_.push_back(static_cast<std::uint32_t>(index));
      swaps_.push_back(static_cast<std::uint32_t>(reversed));
    }
  }
  for (std::size_t turn = 0; turn < half / 2; ++turn) {
    half_turns_.push_back(std::polar(1.0, (-kTurn * static_cast<double>(turn)) / static_cast<double>(half)));
  }
  for (std::size_t turn = 0; turn <= half; ++turn) {
    turns_.push_back(std::polar(1.0, (-kTurn * static_cast<double>(turn)) / static_cast<double>(length)));
  }
  work_.resize(half);
}

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): the loops below stay within the
// lengths made in the constructor; they run some fifty times a block of each channel.
void RealFourier::half_transform() noexcept {
  const std::size_t count = work_.size();
  std::complex<double>* const values = work_.data();
  const std::uint32_t* const swaps = swaps_.data();
  for (std::size_t index = 0; index < swaps_.size(); index += 2) {
    std::swap(values[swaps[index]], values[swaps[index + 1]]);
  }
  const std::complex<double>* const turns = half_turns_.data();
  for (std::size_t length = 2; length <= count; length *= 2) {
    const std::size_t half = length / 2;
    const std::size_t stride = count / length;
    for (std::size_t start = 0; start < count; start += length) {
      std::complex<double>* const low = values + start;
      std::complex<double>* const high = low + half;
      for (std::size_t index = 0; index < half; ++index) {
        // (Multiplied out: std::complex's own product checks for infinities, slowly.)
        const std::complex<double> turn = turns[index * stride];
        const double real = (high[index].real() * turn.real()) - (high[index].imag() * turn.imag());
        const double imag = (high[index].real() * turn.imag()) + (high[index].imag() * turn.real());
        const double even_real = low[index].real();
        const double even_imag = low[index].imag();
        low[index] = {even_real + real, even_imag + imag};
        high[index] = {even_real - real, even_imag - imag};
      }
    }
  }
}

void RealFourier::transform(std::span<const double> values, std::span<std::complex<double>> bins) noexcept {
  const std::size_t half = length_ / 2;
  const double* const in = values.data();
  std::complex<double>* const packed = work_.data();
  for (std::size_t index = 0; index < half; ++index) {
    packed[index] = {in[2 * index], in[(2 * index) + 1]};
  }
  half_transform();
  // Bin k: the even values' transform E plus the odd values' O turned by k/length; from the packed
  // transform Z, E = (Z[k] + conj Z[half-k]) / 2 and O = (Z[k] - conj Z[half-k]) / 2i.
  std::complex<double>* const out = bins.data();
  const std::complex<double>* const turns = turns_.data();
  const double first_real = packed[0].real();
  const double first_imag = packed[0].imag();
  out[0] = {first_real + first_imag, 0.0};
  out[half] = {first_real - first_imag, 0.0};
  constexpr double kHalf = 0.5;
  for (std::size_t bin = 1; bin < half; ++bin) {
    const std::complex<double> here = packed[bin];
    const std::complex<double> there = packed[half - bin];
    const double even_real = kHalf * (here.real() + there.real());
    const double even_imag = kHalf * (here.imag() - there.imag());
    const double odd_real = kHalf * (here.imag() + there.imag());
    const double odd_imag = -kHalf * (here.real() - there.real());
    const std::complex<double> turn = turns[bin];
    out[bin] = {even_real + ((odd_real * turn.real()) - (odd_imag * turn.imag())),
                even_imag + ((odd_real * turn.imag()) + (odd_imag * turn.real()))};
  }
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

}  // namespace foc::dsp
