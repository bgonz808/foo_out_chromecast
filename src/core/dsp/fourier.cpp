#include "core/dsp/fourier.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <numbers>
#include <utility>

namespace foc::dsp {
namespace {

constexpr double kTurn = 2.0 * std::numbers::pi;  // a full turn, in radians
constexpr double kHalf = 0.5;
constexpr std::size_t kLanes = simd::Doubles::kLanes;

// From kPlanar on, the transform of the packed values is done as four blocks, a lane each, side by
// side: with the values in the bit-reversed order, each step but the last two pairs values within a
// block, at the same places in all four, with the same turns - one vector instruction for all four.
// The last two pair the blocks: done four values of each block at a time, turned over so that each
// block's are in a vector of their own. In each value, the arithmetic of one at a time (the plain
// steps below), so the same bins, to the bit.
constexpr std::size_t kBlocks = kLanes;
static_assert(RealFourier::kPlanar / 2 >= kBlocks * kLanes, "a block holds a vector at least");

// The planar transform's work: the packed transform of `values` and its bins 0 to `count` - 1.
struct Planar {
  std::size_t half = 0;  // complex values: length/2
  const double* values = nullptr;
  const std::uint32_t* slots = nullptr;
  const std::complex<double>* half_turns = nullptr;
  const double* last_turns = nullptr;
  const double* split_turns = nullptr;
  double* planes = nullptr;
  std::complex<double>* bins = nullptr;
  std::size_t count = 0;
};

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): within the tables and planes the
// constructor made, of the lengths it made them.

// One step on a pair of values: `low` and `high` become low + turn high and low - turn high, as
// RealFourier::half_transform has it, lane by lane.
FOC_SIMD_KERNEL void butterfly(simd::Doubles& low_real, simd::Doubles& low_imag, simd::Doubles& high_real,
                               simd::Doubles& high_imag, const simd::Doubles& turn_real,
                               const simd::Doubles& turn_imag) noexcept {
  const simd::Doubles real = (high_real * turn_real) - (high_imag * turn_imag);
  const simd::Doubles imag = (high_real * turn_imag) + (high_imag * turn_real);
  const simd::Doubles even_real = low_real;
  const simd::Doubles even_imag = low_imag;
  low_real = even_real + real;
  low_imag = even_imag + imag;
  high_real = even_real - real;
  high_imag = even_imag - imag;
}

FOC_SIMD_KERNEL void planar(const Planar& job) noexcept {
  const std::size_t half = job.half;
  const std::size_t block = half / kBlocks;
  const double* const values = job.values;
  const std::uint32_t* const slots = job.slots;
  const std::complex<double>* const half_turns = job.half_turns;
  double* const block_real = job.planes;  // value m of block b at m * kLanes + b
  double* const block_imag = block_real + half;
  double* const real = block_imag + half;  // the transform, in order
  double* const imag = real + half;
  // Packed values 4j to 4j + 3 are value slots[j] of blocks 0, 2, 1 and 3, in the bit-reversed order.
  for (std::size_t group = 0; group < block; ++group) {
    const simd::Doubles first = simd::load(values + (2 * kLanes * group));
    const simd::Doubles second = simd::load(values + (2 * kLanes * group) + kLanes);
    simd::store(simd::evens(first, second), block_real + slots[group]);
    simd::store(simd::odds(first, second), block_imag + slots[group]);
  }
  for (std::size_t length = 2; length <= block; length *= 2) {
    const std::size_t step = length / 2;
    const std::size_t stride = half / length;
    for (std::size_t start = 0; start < block; start += length) {
      for (std::size_t index = 0; index < step; ++index) {
        const std::complex<double> turn = half_turns[index * stride];
        double* const low_at = block_real + ((start + index) * kLanes);
        double* const low_imag_at = block_imag + ((start + index) * kLanes);
        double* const high_at = low_at + (step * kLanes);
        double* const high_imag_at = low_imag_at + (step * kLanes);
        simd::Doubles low_real = simd::load(low_at);
        simd::Doubles low_imag = simd::load(low_imag_at);
        simd::Doubles high_real = simd::load(high_at);
        simd::Doubles high_imag = simd::load(high_imag_at);
        butterfly(low_real, low_imag, high_real, high_imag, simd::splat(turn.real()),
                  simd::splat(turn.imag()));
        simd::store(low_real, low_at);
        simd::store(low_imag, low_imag_at);
        simd::store(high_real, high_at);
        simd::store(high_imag, high_imag_at);
      }
    }
  }
  // The last two steps: blocks 0 with 1 and 2 with 3 (turns 2m), then 0 with 2 (turns m) and 1 with 3
  // (turns block + m).
  const double* const pair_real = job.last_turns;
  const double* const pair_imag = pair_real + block;
  const double* const last_real = pair_imag + block;
  const double* const last_imag = last_real + (2 * block);
  for (std::size_t first = 0; first < block; first += kLanes) {
    const double* const at_real = block_real + (first * kLanes);
    const double* const at_imag = block_imag + (first * kLanes);
    std::array<simd::Doubles, kBlocks> re =
        simd::turned_over({simd::load(at_real), simd::load(at_real + kLanes),
                           simd::load(at_real + (2 * kLanes)), simd::load(at_real + (3 * kLanes))});
    std::array<simd::Doubles, kBlocks> im =
        simd::turned_over({simd::load(at_imag), simd::load(at_imag + kLanes),
                           simd::load(at_imag + (2 * kLanes)), simd::load(at_imag + (3 * kLanes))});
    const simd::Doubles turn_real = simd::load(pair_real + first);
    const simd::Doubles turn_imag = simd::load(pair_imag + first);
    butterfly(re[0], im[0], re[1], im[1], turn_real, turn_imag);
    butterfly(re[2], im[2], re[3], im[3], turn_real, turn_imag);
    butterfly(re[0], im[0], re[2], im[2], simd::load(last_real + first), simd::load(last_imag + first));
    butterfly(re[1], im[1], re[3], im[3], simd::load(last_real + block + first),
              simd::load(last_imag + block + first));
    simd::store(re[0], real + first);
    simd::store(re[1], real + block + first);
    simd::store(re[2], real + (2 * block) + first);
    simd::store(re[3], real + (3 * block) + first);
    simd::store(im[0], imag + first);
    simd::store(im[1], imag + block + first);
    simd::store(im[2], imag + (2 * block) + first);
    simd::store(im[3], imag + (3 * block) + first);
  }
  // The bins, as RealFourier::transform splits them: kLanes at a time, then the rest one at a time.
  std::complex<double>* const out = job.bins;
  const std::size_t last = std::min(job.count, half);
  const double* const turns_real = job.split_turns;  // turn k at k - 1
  const double* const turns_imag = turns_real + half;
  const simd::Doubles halves = simd::splat(kHalf);
  const simd::Doubles minus_halves = simd::splat(-kHalf);
  std::size_t bin = 1;
  for (; bin + kLanes <= last; bin += kLanes) {
    const simd::Doubles here_real = simd::load(real + bin);
    const simd::Doubles here_imag = simd::load(imag + bin);
    const simd::Doubles there_real = simd::backwards(simd::load(real + (half - bin - 3)));
    const simd::Doubles there_imag = simd::backwards(simd::load(imag + (half - bin - 3)));
    const simd::Doubles even_real = halves * (here_real + there_real);
    const simd::Doubles even_imag = halves * (here_imag - there_imag);
    const simd::Doubles odd_real = halves * (here_imag + there_imag);
    const simd::Doubles odd_imag = minus_halves * (here_real - there_real);
    const simd::Doubles turn_real = simd::load(turns_real + bin - 1);
    const simd::Doubles turn_imag = simd::load(turns_imag + bin - 1);
    const simd::Doubles bin_real = even_real + ((odd_real * turn_real) - (odd_imag * turn_imag));
    const simd::Doubles bin_imag = even_imag + ((odd_real * turn_imag) + (odd_imag * turn_real));
    out[bin] = {bin_real.lane[0], bin_imag.lane[0]};
    out[bin + 1] = {bin_real.lane[1], bin_imag.lane[1]};
    out[bin + 2] = {bin_real.lane[2], bin_imag.lane[2]};
    out[bin + 3] = {bin_real.lane[3], bin_imag.lane[3]};
  }
  for (; bin < last; ++bin) {
    const double even_real = kHalf * (real[bin] + real[half - bin]);
    const double even_imag = kHalf * (imag[bin] - imag[half - bin]);
    const double odd_real = kHalf * (imag[bin] + imag[half - bin]);
    const double odd_imag = -kHalf * (real[bin] - real[half - bin]);
    const double turn_real = turns_real[bin - 1];
    const double turn_imag = turns_imag[bin - 1];
    out[bin] = {even_real + ((odd_real * turn_real) - (odd_imag * turn_imag)),
                even_imag + ((odd_real * turn_imag) + (odd_imag * turn_real))};
  }
  if (job.count > 0) {
    out[0] = {real[0] + imag[0], 0.0};
  }
  if (job.count > half) {
    out[half] = {real[0] - imag[0], 0.0};
  }
}

// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

void planar_baseline(const Planar& job) noexcept {
  planar(job);
}
#if FOC_SIMD_HAVE_VARIANTS
FOC_SIMD_FOR("avx2") void planar_avx2(const Planar& job) noexcept {
  planar(job);
}
#endif

// `index` with its lowest `bits` bits in the reverse order.
std::size_t bits_reversed(std::size_t index, int bits) noexcept {
  std::size_t result = 0;
  for (int bit = 0; bit < bits; ++bit) {
    result = (result << 1U) | ((index >> static_cast<unsigned>(bit)) & 1U);
  }
  return result;
}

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
  if (length < kPlanar) {
    work_.resize(half);
    return;
  }
  const std::size_t block = half / kBlocks;
  const int bits = std::countr_zero(block);
  slots_.resize(block);
  for (std::size_t group = 0; group < block; ++group) {
    slots_[group] = static_cast<std::uint32_t>(bits_reversed(group, bits) * kLanes);
  }
  last_turns_.resize(6 * block);
  for (std::size_t index = 0; index < block; ++index) {
    last_turns_[index] = half_turns_[2 * index].real();
    last_turns_[block + index] = half_turns_[2 * index].imag();
  }
  for (std::size_t index = 0; index < 2 * block; ++index) {
    last_turns_[(2 * block) + index] = half_turns_[index].real();
    last_turns_[(4 * block) + index] = half_turns_[index].imag();
  }
  split_turns_.resize(2 * half);
  for (std::size_t index = 0; index < half; ++index) {
    split_turns_[index] = turns_[index + 1].real();
    split_turns_[half + index] = turns_[index + 1].imag();
  }
  planes_.resize(4 * half);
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
  if (length_ >= kPlanar) {
    const Planar job{.half = half,
                     .values = values.data(),
                     .slots = slots_.data(),
                     .half_turns = half_turns_.data(),
                     .last_turns = last_turns_.data(),
                     .split_turns = split_turns_.data(),
                     .planes = planes_.data(),
                     .bins = bins.data(),
                     .count = bins.size()};
#if FOC_SIMD_HAVE_VARIANTS
    if (simd::in_use() == simd::InstructionSet::Avx2) {
      planar_avx2(job);
      return;
    }
#endif
    planar_baseline(job);
    return;
  }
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
  if (!bins.empty()) {
    out[0] = {first_real + first_imag, 0.0};
  }
  if (bins.size() > half) {
    out[half] = {first_real - first_imag, 0.0};
  }
  for (std::size_t bin = 1; bin < std::min(bins.size(), half); ++bin) {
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
