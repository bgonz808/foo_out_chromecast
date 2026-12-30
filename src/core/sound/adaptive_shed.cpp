#include "core/sound/adaptive_shed.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <optional>
#include <utility>

#include "core/attributes.h"
#include "core/dsp/fourier.h"
#include "core/dsp/fourier_lanes.h"
#include "core/simd/simd.h"

namespace foc::sound {
namespace {

constexpr double kBitDecibels = 6.020599913279624;  // 20 log10(2)
constexpr double kLowest = 20.0;                    // Hz, the analyses' range, to Tuning::top_hz
constexpr double kHighest = 16000.0;                // the shaping's: more noise over it (make_target)
constexpr double kMeasuredFrom = 100.0;             // Hz: noise_under's lowest band, to kHighest
constexpr double kHighestShare = 0.4535;            // (or this much of the rate, if less)
constexpr double kSkewDecibels = 36.0;              // the low frequencies' reading lowered: at 20 Hz ...
constexpr double kSkewTop = 3450.0;                 // ... easing (a sine's quarter, in log frequency) to here
constexpr double kTiny = 1e-30;
constexpr double kHalf = 0.5;
constexpr double kPowerDecibels = 10.0;           // dB per tenfold power
constexpr double kTurn = 2.0 * std::numbers::pi;  // a full turn, in radians

// What sets each level apart: the most noise at the quietest pair of bins plus `quietest`, or the
// average less `average`, dB; `under_rms` bits kept under the block's RMS at least; `clips` rounded
// samples a block may clip; `kept` bits a sample keeps at least, whatever the analyses allow (loud,
// dense music reaches it at the deeper levels: 18 of 24 bits gone with 6 kept). The levels stand
// about 5 dB of noise margin apart (PEAQ's total NMR, negated: how far the noise stays under what the
// music masks). Medians on 12 clips, 2026-12-29: 55, 50, 45, 40, 34, 30, 24, 19, 14, 9 and 6 dB, at
// 716, 650, 592, 540, 465, 405, 347, 293, 247, 211 and 180 kbit/s (lossless about 1000). Levels 3 to
// 6 are those fitted to lossyWAV 1.4.2's choices from outside (its levels I, E, S and P; S its
// default, "considered to be transparent"). 8 to 11 go past them on purpose, to hear what the shed
// takes and how far it goes: PEAQ ODG medians -0.12, -0.43, -1.20 and -2.92 (level 7: +0.14).
struct Level {
  double quietest = 0.0;
  double average = 0.0;
  double under_rms = 0.0;
  unsigned clips = 0;
  unsigned kept = 6;
};
constexpr std::array<Level, AdaptiveShed::kLevels> kLevelRules{
    {{.quietest = -21.0, .average = 40.0, .under_rms = 6.0, .clips = 0},
     {.quietest = -15.0, .average = 36.0, .under_rms = 5.5, .clips = 0},
     {.quietest = -9.0, .average = 32.0, .under_rms = 5.0, .clips = 0},
     {.quietest = -3.0, .average = 28.0, .under_rms = 4.5, .clips = 0},
     {.quietest = 6.0, .average = 23.5, .under_rms = 3.5, .clips = 2},
     {.quietest = 12.0, .average = 18.0, .under_rms = 3.0, .clips = 3},
     {.quietest = 15.0, .average = 10.0, .under_rms = 2.3, .clips = 4, .kept = 5},
     {.quietest = 24.0, .average = 2.0, .under_rms = 1.5, .clips = 6, .kept = 5},
     {.quietest = 30.0, .average = -2.0, .under_rms = 1.0, .clips = 8, .kept = 4},
     {.quietest = 36.0, .average = -6.0, .under_rms = 0.5, .clips = 12, .kept = 3},
     {.quietest = 48.0, .average = -12.0, .under_rms = 0.0, .clips = 16, .kept = 2}}};

// The shaping target: bands 100 Hz wide, then a fifth of their frequency, at most 1 kHz; 10 dB
// more room under 500 Hz than over 4 kHz; over 16 kHz, 15 dB more noise than at it; neighbors at
// most 5 dB apart; at most 10 dB under flat noise or 20 over (a filter that stays gentle).
constexpr double kBandNarrowest = 100.0;
constexpr double kBandWidest = 1000.0;
constexpr double kBandShare = 0.2;
constexpr double kRoomLow = 10.0;
constexpr double kRoomFrom = 500.0;
constexpr double kRoomTo = 4000.0;
constexpr double kAboveHighest = 15.0;
constexpr double kNeighbors = 5.0;
constexpr double kUnderFlat = 10.0;
constexpr double kOverFlat = 20.0;
constexpr double kNoiseLimit = 64.0;  // steps: the most noise fed back (after a clip, not before)

double decibels(double power) noexcept {
  return kPowerDecibels * std::log10(power + kTiny);
}

double power_of(double level) noexcept {
  constexpr double kTen = 10.0;
  return std::pow(kTen, level / kPowerDecibels);
}

// The analyses' lengths, at 44.1 and 48 kHz; at higher rates twice or four times as long.
constexpr std::size_t kShortest = 32;
constexpr std::size_t kShort = 64;
constexpr std::size_t kLong = 1024;
constexpr std::size_t kMostScale = 4;
static_assert(kLong >= 2 * AdaptiveShed::kBlock, "the history holds a whole block, at least");
static_assert(kLong % (4 * simd::Doubles::kLanes) == 0, "the long window is summed in 4 kLanes sums");
static_assert((2 * AdaptiveShed::kBlock / (kShort * kMostScale)) % simd::Doubles::kLanes == 0,
              "the short analyses' windows go in whole sets of lanes");

std::size_t scale_for(std::uint32_t sample_rate) noexcept {
  constexpr std::uint32_t kDouble = 64000;
  constexpr std::uint32_t kFourfold = 128000;
  if (sample_rate < kDouble) {
    return 1;
  }
  return sample_rate < kFourfold ? 2 : 4;
}

// Levinson-Durbin: the prediction filter a[1..order] (A(z) = 1 + sum a_k z^-k; `filter` holds a_1
// on) of autocorrelation `correlation` (r[0] .. r[order]); its inverse, 1/A, has r's spectrum.
void levinson(std::span<const double> correlation, std::span<double> filter) noexcept {
  std::ranges::fill(filter, 0.0);
  std::array<double, AdaptiveShed::kOrder> before{};
  double error = correlation[0];
  for (std::size_t order = 1; order <= filter.size(); ++order) {
    double sum = correlation[order];
    for (std::size_t k = 1; k < order; ++k) {
      sum += filter[k - 1] * correlation[order - k];
    }
    const double reflection = -sum / error;
    std::copy_n(filter.begin(), order - 1, before.begin());
    for (std::size_t k = 1; k < order; ++k) {
      filter[k - 1] = before.at(k - 1) + (reflection * before.at(order - k - 1));
    }
    filter[order - 1] = reflection;
    error *= 1.0 - (reflection * reflection);
    if (error <= 0.0) {
      return;
    }
  }
}

// The bits a window hides, from its readings: the quietest pair of neighboring bins (their average)
// and the average of all. 0 on digital silence (nothing to hide noise under).
int bits_of(double quietest, double average, double rounding_decibels, const Level& rules) noexcept {
  if (quietest <= 0.0 || average <= 0.0) {
    return 0;
  }
  const double most = std::min(decibels(quietest) + rules.quietest, decibels(average) - rules.average);
  return static_cast<int>(std::max(std::floor((most - rounding_decibels) / kBitDecibels), -1.0));
}

// The bits one window's transform hides: `bins` from the analysis's first to its last, `skew` the
// readings' lowering on each.
int bits_hidden(std::span<const std::complex<double>> bins, std::span<const double> skew,
                double rounding_decibels, const Level& rules) noexcept {
  double sum = 0.0;
  double quietest = std::numeric_limits<double>::max();
  double previous = 0.0;
  for (std::size_t bin = 0; bin < bins.size(); ++bin) {
    const double reading = std::norm(bins[bin]) * skew[bin];
    sum += reading;
    if (bin != 0) {
      quietest = std::min(quietest, kHalf * (previous + reading));
    }
    previous = reading;
  }
  return bits_of(quietest, sum / static_cast<double>(bins.size()), rounding_decibels, rules);
}

// The short analyses' windows, simd::Doubles::kLanes at a time, side by side: `hop` frames apart,
// and what reading them takes. The same arithmetic as one at a time (the long analysis's: window,
// transform, bits_hidden), in each lane, step for step - so the same bits, to the bit.
constexpr std::size_t kLanes = simd::Doubles::kLanes;
using Bits = std::array<int, kLanes>;
struct Windows {
  const double* signal = nullptr;  // the first window's first frame
  std::size_t hop = 0;
  const dsp::RealFourier* fourier = nullptr;
  const double* window = nullptr;  // the Hann window
  const double* skew = nullptr;    // per bin read, from `first_bin`
  std::size_t first_bin = 0;
  std::size_t bins = 0;  // read
  double rounding_decibels = 0.0;
  const Level* rules = nullptr;
  simd::Doubles* frames = nullptr;  // scratch: the windows' frames, side by side (the length)
  simd::Doubles* real = nullptr;    // scratch: their packed values (half the length each)
  simd::Doubles* imag = nullptr;
};

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): within the windows, the scratch the
// caller sized for the longest short analysis, and the analysis's window and skew.
FOC_SIMD_KERNEL Bits windows_kernel(const Windows& job) noexcept {
  using simd::Doubles;
  const std::size_t length = job.fourier->length();
  // Each window's frames, side by side, and its mean (its DC, taken out).
  Doubles sum{};
  for (std::size_t index = 0; index < length; ++index) {
    const double* const at = job.signal + index;
    const Doubles frame{{at[0], at[job.hop], at[2 * job.hop], at[3 * job.hop]}};
    job.frames[index] = frame;
    sum = sum + frame;
  }
  const Doubles mean = sum / simd::splat(static_cast<double>(length));
  // Windowed, and packed as RealFourier packs: value 2k as value k's real part, 2k+1 its imaginary.
  for (std::size_t index = 0; index < length / 2; ++index) {
    job.real[index] = (job.frames[2 * index] - mean) * simd::splat(job.window[2 * index]);
    job.imag[index] = (job.frames[(2 * index) + 1] - mean) * simd::splat(job.window[(2 * index) + 1]);
  }
  dsp::half_transform_lanes(*job.fourier, job.real, job.imag);
  // bits_hidden's readings.
  Doubles total{};
  Doubles quietest = simd::splat(std::numeric_limits<double>::max());
  Doubles previous{};
  for (std::size_t bin = 0; bin < job.bins; ++bin) {
    Doubles real;
    Doubles imag;
    dsp::bin_lanes(*job.fourier, job.real, job.imag, job.first_bin + bin, real, imag);
    const Doubles reading = ((real * real) + (imag * imag)) * simd::splat(job.skew[bin]);
    total = total + reading;
    if (bin != 0) {
      quietest = simd::lesser(quietest, simd::splat(kHalf) * (previous + reading));
    }
    previous = reading;
  }
  Bits bits{};
  for (std::size_t lane = 0; lane < kLanes; ++lane) {
    bits.at(lane) = bits_of(quietest.lane[lane], total.lane[lane] / static_cast<double>(job.bins),
                            job.rounding_decibels, *job.rules);
  }
  return bits;
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

Bits windows_baseline(const Windows& job) noexcept {
  return windows_kernel(job);
}
#if FOC_SIMD_HAVE_VARIANTS
FOC_SIMD_FOR("avx2") Bits windows_avx2(const Windows& job) noexcept {
  return windows_kernel(job);
}
#endif

using WindowsVariant = Bits (*)(const Windows&) noexcept;
WindowsVariant windows_variant() noexcept {
#if FOC_SIMD_HAVE_VARIANTS
  if (simd::in_use() == simd::InstructionSet::Avx2) {
    return windows_avx2;
  }
#endif
  return windows_baseline;
}

// floor(value), exact (to 2^63), without the library's call: the x64 baseline (SSE2) has no rounding
// instruction, and in the shed's rounding that call sat on the path from each sample to the next.
FOC_SIMD_KERNEL double floor_of(double value) noexcept {
  const auto whole = static_cast<double>(static_cast<std::int64_t>(value));
  return whole > value ? whole - 1.0 : whole;
}

// One pass of round_block's rounding, in steps: the block rounded to whole steps with the noise fed
// back through the filter; the samples it clipped. The taps before the newest go kLanes at a time:
// `backwards` holds them in groups, each group's last first, so that a group meets the noise values
// it multiplies read forwards; the oldest group first, so that the noise worked out last joins the
// sum last. What is fed back, all but the newest noise's share, is taken from the sound before that
// share is: only the share waits on the sample before. Built for any x86 processor, and for SSE4.1
// (its rounding instruction for the floor: on the path from each sample to the next) and AVX2, which
// all give the same bits.
constexpr std::size_t kTapGroups = AdaptiveShed::kOrder / kLanes;
struct Pass {
  const double* block = nullptr;             // kBlock samples
  const simd::Doubles* backwards = nullptr;  // kTapGroups
  double newest = 0.0;                       // the filter's first tap
  double inverse = 0.0;                      // 1 / the step
  double low = 0.0;                          // the lowest whole step, and the highest
  double high = 0.0;
  double* noise = nullptr;    // noise_: a 0, kOrder past values, then the block's
  double* rounded = nullptr;  // kBlock
};

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): within the block, noise_ and rounded_
template <bool RoundingInstruction>
FOC_SIMD_KERNEL unsigned round_kernel(const Pass& job) noexcept {
  constexpr std::size_t kOrder = AdaptiveShed::kOrder;
  const double* const block = job.block;
  const simd::Doubles* const backwards = job.backwards;
  double* const noise = job.noise;
  double* const rounded = job.rounded;
  unsigned clips = 0;
  double last = noise[kOrder];  // the noise one sample before
  for (std::size_t index = 0; index < AdaptiveShed::kBlock; ++index) {
    const double* const past = noise + index + kOrder - 1;  // past[-k]: the noise k+2 samples back
    simd::Doubles sums{};
    for (std::size_t group = kTapGroups; group-- > 0;) {
      sums = sums + (backwards[group] * simd::load(past - (group * kLanes) - (kLanes - 1)));
    }
    const double sound = block[index] * job.inverse;
    const double early = (sound + kHalf) - ((sums.lane[0] + sums.lane[1]) + (sums.lane[2] + sums.lane[3]));
    const double unrounded = early - (job.newest * last);
    double value = 0.0;
    if constexpr (RoundingInstruction) {
      value = std::floor(unrounded);
    } else {
      value = floor_of(unrounded);
    }
    if (value > job.high || value < job.low) {
      // A sample already past the last whole step is not counted: only what the rounding clips.
      clips += sound <= job.high && sound >= job.low ? 1U : 0U;
      value = std::clamp(value, job.low, job.high);
    }
    last = std::clamp(value - sound, -kNoiseLimit, kNoiseLimit);
    noise[kOrder + 1 + index] = last;
    rounded[index] = value;
  }
  return clips;
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

unsigned round_baseline(const Pass& job) noexcept {
  return round_kernel<false>(job);
}
#if FOC_SIMD_HAVE_VARIANTS
FOC_SIMD_FOR("sse4.1") unsigned round_sse41(const Pass& job) noexcept {
  return round_kernel<true>(job);
}
FOC_SIMD_FOR("avx2") unsigned round_avx2(const Pass& job) noexcept {
  return round_kernel<true>(job);
}
#endif
using RoundVariant = unsigned (*)(const Pass&) noexcept;
RoundVariant round_variant() noexcept {
#if FOC_SIMD_HAVE_VARIANTS
  switch (simd::in_use()) {
    case simd::InstructionSet::Avx2:
      return round_avx2;
    case simd::InstructionSet::Sse41:
      return round_sse41;
    case simd::InstructionSet::Best:
    case simd::InstructionSet::Baseline:
      break;
  }
#endif
  return round_baseline;
}

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): within the windows and the spectrum

// The long analysis's window: `length` frames (a multiple of 4 kLanes) less their mean, times the
// window, into `out`. The mean summed in 4 kLanes running sums, not one: a chain a quarter as long,
// a lane each.
FOC_SIMD_KERNEL void long_window_kernel(const double* segment, const double* window, double* out,
                                        std::size_t length) noexcept {
  std::array<simd::Doubles, 4> sums{};
  for (std::size_t index = 0; index < length; index += sums.size() * kLanes) {
    sums[0] = sums[0] + simd::load(segment + index);
    sums[1] = sums[1] + simd::load(segment + index + kLanes);
    sums[2] = sums[2] + simd::load(segment + index + (2 * kLanes));
    sums[3] = sums[3] + simd::load(segment + index + (3 * kLanes));
  }
  const simd::Doubles sum = (sums[0] + sums[1]) + (sums[2] + sums[3]);
  const simd::Doubles mean =
      simd::splat(((sum.lane[0] + sum.lane[1]) + (sum.lane[2] + sum.lane[3])) / static_cast<double>(length));
  for (std::size_t index = 0; index < length; index += kLanes) {
    simd::store((simd::load(segment + index) - mean) * simd::load(window + index), out + index);
  }
}

// The shaping filter's even spectrum, into `even` (`length` of it, and kLanes - 1 more): bins 0 to
// length/2 from the bands' levels and slopes (AdaptiveShed::bin_bands_ and bin_offsets_), kLanes at a
// time, as powers; then bin length - k the same as bin k.
struct Spectrum {
  const std::uint32_t* bands = nullptr;
  const double* offsets = nullptr;
  const double* levels = nullptr;  // per band, dB
  const double* slopes = nullptr;  // per band, dB a Hz
  double* even = nullptr;
  std::size_t length = 0;
};
FOC_SIMD_KERNEL void powers_kernel(const Spectrum& job) noexcept {
  constexpr double kTwosPerDecibel = std::numbers::ln10 / (std::numbers::ln2 * kPowerDecibels);
  const std::uint32_t* const bands = job.bands;
  const double* const levels = job.levels;
  const double* const slopes = job.slopes;
  double* const even = job.even;
  const std::size_t length = job.length;
  const std::size_t half = length / 2;
  for (std::size_t bin = 0; bin <= half; bin += kLanes) {
    const std::uint32_t* const band = bands + bin;
    const simd::Doubles level{{levels[band[0]], levels[band[1]], levels[band[2]], levels[band[3]]}};
    const simd::Doubles slope{{slopes[band[0]], slopes[band[1]], slopes[band[2]], slopes[band[3]]}};
    const simd::Doubles twos =
        (level + (simd::load(job.offsets + bin) * slope)) * simd::splat(kTwosPerDecibel);
    simd::store(simd::exp2(twos), even + bin);
  }
  // (The last group writes bin length/2 again, unchanged.)
  for (std::size_t bin = 1; bin < half; bin += kLanes) {
    simd::store(simd::backwards(simd::load(even + bin)), even + (length - bin - (kLanes - 1)));
  }
}

// The following top's readings (AdaptiveShed::follow): the long analysis's power from
// `reference_first` to `first`, summed (returned), and each group of kLanes bins from `first` on, its
// own sum into `sums`. Both on multiples of kLanes: a vector a group.
struct Groups {
  const double* power = nullptr;
  std::size_t reference_first = 0;
  std::size_t first = 0;
  std::size_t groups = 0;
  double* sums = nullptr;
};
FOC_SIMD_KERNEL double groups_kernel(const Groups& job) noexcept {
  simd::Doubles reference{};
  for (std::size_t bin = job.reference_first; bin < job.first; bin += kLanes) {
    reference = reference + simd::load(job.power + bin);
  }
  for (std::size_t group = 0; group < job.groups; ++group) {
    const simd::Doubles four = simd::load(job.power + job.first + (group * kLanes));
    job.sums[group] = (four.lane[0] + four.lane[1]) + (four.lane[2] + four.lane[3]);
  }
  return (reference.lane[0] + reference.lane[1]) + (reference.lane[2] + reference.lane[3]);
}

// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

// The following top (Tuning::follows; 12 clips and 4 copies cut at 13 kHz, 2026-12-27): groups of
// kLanes bins from 12 kHz up, against the mean from 8 kHz to them. A group 30 dB under it (full-band
// music's top bands were 2-21 dB under in the median block, 42 in its quietest 1%; a cut's 70-114) or
// within 10 dB of one source step's rounding is empty - and so is one over that in a block but not the
// one before: a blip (a loud master's clipped peaks splash over its own cut, mostly for one block; read
// as sound, each held the top up 2 s: low-pass copies of 7 clips kept up to 46% more at level 5, for
// no better PEAQ at the same rate; 2026-12-30). One empty for 2 s in a row stops counting, one with
// sound counts again at once. Under the highest that counts (if not the top's own), the top
// comes down past the cut's slope too: the groups 10 dB under the mean, at most 3 (a 13 kHz cut read
// to 13.25 kHz still kept 655-700 kbit/s, to 13.1: 342-376) - and no lower than 12 kHz (under it the
// average limits, not the quietest). Over it, to 16 kHz, the noise stays 20 dB under the last band of
// music.
constexpr double kFollowLowest = 12000.0;
constexpr double kFollowReference = 8000.0;
constexpr double kEmptyShare = 1e-3;  // 30 dB under the reference
constexpr double kSlopeShare = 1e-1;  // 10 dB
constexpr double kFloorOver = 10.0;   // dB over one source step's rounding noise
constexpr double kHoldSeconds = 2.0;
constexpr std::ptrdiff_t kSlopeGroups = 3;
constexpr double kOverTopUnder = 20.0;  // dB

struct LongKernels {
  void (*window)(const double*, const double*, double*, std::size_t) noexcept;
  void (*powers)(const Spectrum&) noexcept;
  double (*groups)(const Groups&) noexcept;
};
void long_window_baseline(const double* segment, const double* window, double* out,
                          std::size_t length) noexcept {
  long_window_kernel(segment, window, out, length);
}
void powers_baseline(const Spectrum& job) noexcept {
  powers_kernel(job);
}
double groups_baseline(const Groups& job) noexcept {
  return groups_kernel(job);
}
#if FOC_SIMD_HAVE_VARIANTS
FOC_SIMD_FOR("avx2")
void long_window_avx2(const double* segment, const double* window, double* out, std::size_t length) noexcept {
  long_window_kernel(segment, window, out, length);
}
FOC_SIMD_FOR("avx2") void powers_avx2(const Spectrum& job) noexcept {
  powers_kernel(job);
}
FOC_SIMD_FOR("avx2") double groups_avx2(const Groups& job) noexcept {
  return groups_kernel(job);
}
#endif
LongKernels long_kernels() noexcept {
#if FOC_SIMD_HAVE_VARIANTS
  if (simd::in_use() == simd::InstructionSet::Avx2) {
    return {.window = long_window_avx2, .powers = powers_avx2, .groups = groups_avx2};
  }
#endif
  return {.window = long_window_baseline, .powers = powers_baseline, .groups = groups_baseline};
}

// The bits any of the samples sets: its low zeros are those zero in every sample already (16-bit
// sound in a 24-bit stream has 8).
std::uint32_t bits_set(std::span<const std::int32_t> samples) noexcept {
  std::uint32_t any = 0;
  for (const std::int32_t sample : samples) {
    any |= static_cast<std::uint32_t>(sample);
  }
  return any;
}

}  // namespace

AdaptiveShed::AdaptiveShed(std::uint32_t sample_rate, std::size_t channels, unsigned bits_per_sample,
                           unsigned level, Tuning tuning)
    : sample_rate_(std::max<std::uint32_t>(sample_rate, 1)),
      bits_(bits_per_sample),
      channel_count_(channels != 0 && (bits_per_sample == 16 || bits_per_sample == 24) ? channels : 0),
      tuning_(tuning) {
  set_level(level);
}

void AdaptiveShed::set_level(unsigned level) {
  const unsigned wanted = channel_count_ != 0 && level <= kLevels ? level : 0;
  if (wanted != 0 && level_ == 0) {
    if (analyses_.empty()) {
      build();
    }
    for (Channel& channel : channels_) {
      std::ranges::fill(channel.history, 0.0);
      channel.noise = {};
      channel.filter = {};
      channel.step = 1.0;
      channel.top_hz = ceiling_hz_;
      channel.empty_for = {};
      channel.under_for = {};
      channel.heard = 0;
    }
  }
  if (wanted == 0 || level_ == 0) {
    // (On to another level, the bits it removed are kept: from there they grow by one a block, so a
    // fresh start would send near-lossless blocks for a moment - 681 kbit/s for the quarter second
    // after a step from level 4 to 7 of the 9 then, where 7 takes 267: measured 2026-12-29.)
    for (Channel& channel : channels_) {
      channel.removed = 0;
    }
  }
  level_ = wanted;
}

void AdaptiveShed::retune(Tuning tuning) {
  if (tuning == tuning_) {
    return;
  }
  const bool refit = tuning.top_hz != tuning_.top_hz || tuning.follows != tuning_.follows;
  const bool reshaped = tuning.shaped != tuning_.shaped;
  tuning_ = tuning;
  if (analyses_.empty()) {
    return;  // (built with it the first time it is on)
  }
  if (refit) {
    fit_top();
  }
  for (Channel& channel : channels_) {
    if (refit) {  // (a following top starts again at the new one: down after its hold)
      channel.top_hz = ceiling_hz_;
      channel.empty_for = {};
      channel.under_for = {};
      channel.heard = 0;
    }
    if (reshaped) {
      channel.filter = {};  // (unshaped, it is never made: all zero, the noise flat)
    }
  }
}

void AdaptiveShed::fit_top() {
  const double rate = sample_rate_;
  const double highest = std::min(static_cast<double>(tuning_.top_hz), kHighestShare * rate);
  for (Analysis& analysis : analyses_) {
    const auto length = static_cast<double>(analysis.length);
    analysis.last_bin = static_cast<std::size_t>(std::floor(highest * length / rate));
    analysis.last_bin = std::min(analysis.last_bin, (analysis.length / 2) - 1);
    analysis.skew.clear();  // (its room made for the whole half in build: none made here)
    for (std::size_t bin = analysis.first_bin; bin <= analysis.last_bin; ++bin) {
      const double frequency = static_cast<double>(bin) * rate / length;
      const double reach = std::clamp(
          std::log(std::max(frequency, kLowest) / kLowest) / std::log(kSkewTop / kLowest), 0.0, 1.0);
      const double lowered = -kSkewDecibels * (1.0 - std::sin(kHalf * std::numbers::pi * reach));
      analysis.skew.push_back(power_of(lowered));
    }
  }
  const Analysis& long_analysis = analyses_.back();
  ceiling_hz_ = static_cast<std::uint32_t>(std::lround(highest));
  groups_ = tuning_.follows && long_analysis.last_bin > lowest_bin_
                ? std::min(kMostGroups, ((long_analysis.last_bin - group_first_) / kLanes) + 1)
                : 0;
  for (std::size_t index = 0; index < analyses_.size(); ++index) {
    reading_.at(index) = analyses_[index].skew.size();
  }
}

void AdaptiveShed::build() {
  const std::size_t scale = scale_for(sample_rate_);
  const double rate = sample_rate_;
  for (const std::size_t base : {kShortest, kShort, kLong}) {
    Analysis analysis(base * scale);
    const auto length = static_cast<double>(analysis.length);
    analysis.first_bin = static_cast<std::size_t>(std::ceil(kLowest * length / rate));
    analysis.first_bin = std::max<std::size_t>(analysis.first_bin, 1);
    analysis.window.resize(analysis.length);
    for (std::size_t index = 0; index < analysis.length; ++index) {
      analysis.window.at(index) = kHalf - (kHalf * std::cos(kTurn * static_cast<double>(index) / length));
    }
    analysis.skew.reserve(analysis.length / 2);  // (fit_top: any top)
    // Rounding to a step of 1 leaves noise of 1/12 a sample; a Hann window of N reads it, in each
    // bin, times the sum of its squares, 3N/8: N/32 in all.
    analysis.rounding_decibels = decibels(length / static_cast<double>(kShortest));
    analyses_.push_back(std::move(analysis));
  }
  const std::size_t longest = analyses_.back().length;
  history_ = longest - kBlock;
  const double bin_width = rate / static_cast<double>(longest);
  for (double edge = 0.0; edge < kHalf * rate;) {
    const double width = std::clamp(kBandShare * edge, kBandNarrowest, kBandWidest);
    const double end = std::min(edge + width, kHalf * rate);
    Band band;
    band.first = static_cast<std::size_t>(std::ceil(edge / bin_width));
    band.last = static_cast<std::size_t>(std::ceil(end / bin_width)) - 1;
    band.centre = kHalf * (edge + end);
    band.width = end - edge;
    const double reach = std::clamp(
        std::log(std::max(band.centre, kRoomFrom) / kRoomFrom) / std::log(kRoomTo / kRoomFrom), 0.0, 1.0);
    band.room = kRoomLow * (1.0 - reach);
    if (band.last >= band.first) {
      bands_.push_back(band);
    }
    edge = end;
  }
  for (std::size_t band = 0; band + 1 < bands_.size(); ++band) {
    bands_[band].reach = 1.0 / (bands_[band + 1].centre - bands_[band].centre);
  }
  slopes_.assign(bands_.size(), 0.0);
  // Each bin's band, and its Hz past the band's centre, for the shaping spectrum (make_filter).
  bin_bands_.resize((longest / 2) + kLanes);
  bin_offsets_.resize((longest / 2) + kLanes);
  std::size_t band = 0;
  for (std::size_t bin = 0; bin < bin_bands_.size(); ++bin) {
    const double frequency = static_cast<double>(std::min(bin, longest / 2)) * bin_width;
    while (band + 1 < bands_.size() && bands_[band + 1].centre <= frequency) {
      ++band;
    }
    bin_bands_[bin] = static_cast<std::uint32_t>(band);
    bin_offsets_[bin] = band + 1 < bands_.size() ? std::max(frequency - bands_[band].centre, 0.0) : 0.0;
  }
  channels_.resize(channel_count_);
  for (Channel& channel : channels_) {
    channel.history.assign(history_, 0.0);
  }
  // The following top's groups and its reference, on multiples of kLanes bins (follow()).
  lowest_bin_ = static_cast<std::size_t>(std::floor(kFollowLowest / bin_width));
  group_first_ = ((lowest_bin_ + 1) / kLanes) * kLanes;
  reference_first_ = (static_cast<std::size_t>(std::ceil(kFollowReference / bin_width)) / kLanes) * kLanes;
  constexpr long kMostHold = UINT16_MAX;
  hold_ = static_cast<std::uint16_t>(
      std::clamp(std::lround(kHoldSeconds * rate / static_cast<double>(kBlock)), 1L, kMostHold));
  fit_top();
  signal_.resize(history_ + kBlock);
  windowed_.resize(longest);
  bins_.resize((longest / 2) + 1);
  power_.resize((longest / 2) + kLanes);  // (the last group may read a few bins past the top: zeros)
  band_levels_.resize(bands_.size());
  target_.resize(bands_.size());
  noise_.resize(1 + kOrder + kBlock);
  lanes_.resize(2 * analyses_.at(1).length);  // the longest short analysis: its frames, then its values
  rounded_.resize(kBlock);
}

unsigned AdaptiveShed::removed(std::size_t channel) const noexcept {
  return channel < channels_.size() ? channels_[channel].removed : 0;
}

unsigned AdaptiveShed::zero_before(std::size_t channel) const noexcept {
  return channel < channels_.size() ? channels_[channel].zero_before : 0;
}

std::uint32_t AdaptiveShed::top_hz(std::size_t channel) const noexcept {
  return channel < channels_.size() ? channels_[channel].top_hz : 0;
}

std::uint32_t AdaptiveShed::top_hz() const noexcept {
  if (level_ == 0) {
    return 0;
  }
  std::uint32_t highest = 0;
  for (const Channel& channel : channels_) {
    highest = std::max(highest, channel.top_hz);
  }
  return highest;
}

bool AdaptiveShed::apply(std::span<std::vector<std::int32_t>> channels, std::size_t frames) noexcept {
  noise_under_.reset();
  if (level_ == 0 || frames != kBlock || channels.size() != channels_.size()) {
    return false;
  }
  const Level& rules = kLevelRules.at(level_ - 1);
  // The block's RMS, the least of its channels', in bits: some are kept under it.
  double least = std::numeric_limits<double>::max();
  for (const std::vector<std::int32_t>& samples : channels) {
    double squares = 0.0;
    for (const std::int32_t sample : std::span(samples).first(kBlock)) {
      squares += static_cast<double>(sample) * static_cast<double>(sample);
    }
    least = std::min(least, std::sqrt(squares / static_cast<double>(kBlock)));
  }
  const int under_rms = static_cast<int>(std::floor(std::log2(std::max(least, 1.0)) - rules.under_rms));
  const int all_but = static_cast<int>(bits_) - static_cast<int>(rules.kept);
  for (std::size_t index = 0; index < channels.size(); ++index) {
    Channel& channel = channels_[index];
    const std::span<std::int32_t> samples = std::span(channels[index]).first(kBlock);
    std::ranges::copy(channel.history, signal_.begin());
    std::ranges::transform(samples, signal_.begin() + static_cast<std::ptrdiff_t>(history_),
                           [](std::int32_t sample) { return static_cast<double>(sample); });
    const std::uint32_t any = bits_set(samples);
    const unsigned spare = any == 0 ? 0 : static_cast<unsigned>(std::countr_zero(any));  // (0 for silence)
    channel.zero_before = any == 0 ? bits_ : spare;
    const int allowed = allowed_bits(channel, spare);
    int bits = std::min({allowed, under_rms, all_but, static_cast<int>(channel.removed) + 1});
    bool target_made = false;
    if (channel.top_hz != ceiling_hz_ && std::cmp_greater(bits, spare)) {
      // Under a cut: the noise over the top held under the music below it.
      if (tuning_.shaped) {
        make_target();
      } else {
        band_levels();
      }
      target_made = tuning_.shaped;
      bits = std::min(bits, over_top_bits());
    }
    if (tuning_.shaped && std::cmp_greater(bits, spare)) {
      if (!target_made) {
        make_target();
      }
      make_filter(channel);  // (not shaped: the filter stays all zero, the noise flat)
    }
    channel.removed = round_block(channel, samples, static_cast<unsigned>(std::max(bits, 0)), spare);
    if (channel.removed > spare) {
      // (power_ is this channel's: a block that rounds read it whole)
      note_noise(channel.removed, channel.top_hz);
    }
    std::copy(signal_.end() - static_cast<std::ptrdiff_t>(history_), signal_.end(), channel.history.begin());
  }
  return true;
}

int AdaptiveShed::allowed_bits(Channel& channel, unsigned spare) noexcept {
  const Level& rules = kLevelRules.at(level_ - 1);
  const WindowsVariant short_windows = windows_variant();
  int allowed = std::numeric_limits<int>::max();
  // Following, the long one first: its spectrum sets the top the short ones read to. Else last, as
  // the short ones may find nothing to hide first.
  const bool follows = groups_ != 0;
  if (follows) {
    read_long();
    follow(channel, spare);
    allowed = long_bits();
  }
  for (std::size_t index = 0; index + 1 < analyses_.size(); ++index) {
    // The short analyses every half length, the last ending with the block: kLanes at a time.
    Analysis& analysis = analyses_[index];
    const std::size_t length = analysis.length;
    const std::size_t first = history_ - (length / 2);
    Windows job{.hop = length / 2,
                .fourier = &analysis.fourier,
                .window = analysis.window.data(),
                .skew = analysis.skew.data(),
                .first_bin = analysis.first_bin,
                .bins = reading_.at(index),
                .rounding_decibels = analysis.rounding_decibels,
                .rules = &rules,
                .frames = lanes_.data(),
                .real = std::span(lanes_).subspan(length).data(),
                .imag = std::span(lanes_).subspan(length + (length / 2)).data()};
    for (std::size_t window = 0; window < 2 * kBlock / length; window += kLanes) {
      job.signal = std::span<const double>(signal_).subspan(first + (window * length / 2)).data();
      for (const int bits : short_windows(job)) {
        allowed = std::min(allowed, bits);
      }
      if (allowed <= 0) {
        return 0;  // (no more to learn: none or less is none)
      }
    }
  }
  if (!follows) {
    read_long();
    allowed = std::min(allowed, long_bits());
  }
  return std::max(allowed, 0);
}

void AdaptiveShed::read_long() noexcept {
  // The long analysis, ending with the block.
  Analysis& analysis = analyses_.back();
  const std::size_t length = analysis.length;
  const auto segment = std::span<const double>(signal_).subspan(history_ + kBlock - length, length);
  const std::span<double> windowed = std::span(windowed_).first(length);
  const std::span<std::complex<double>> values = std::span(bins_).first((length / 2) + 1);
  long_kernels().window(segment.data(), analysis.window.data(), windowed.data(), length);
  analysis.fourier.transform(windowed, values);
  std::ranges::transform(values, power_.begin(), [](std::complex<double> bin) { return std::norm(bin); });
}

int AdaptiveShed::long_bits() noexcept {
  const Analysis& analysis = analyses_.back();
  const std::size_t bins = reading_.back();
  return bits_hidden(std::span<const std::complex<double>>(bins_).subspan(analysis.first_bin, bins),
                     std::span(analysis.skew).first(bins), analysis.rounding_decibels,
                     kLevelRules.at(level_ - 1));
}

void AdaptiveShed::follow(Channel& channel, unsigned spare) noexcept {
  // Each group's power and the reference's (its mean a bin), compared as powers: a group is kLanes bins.
  const double reference = long_kernels().groups({.power = power_.data(),
                                                  .reference_first = reference_first_,
                                                  .first = group_first_,
                                                  .groups = groups_,
                                                  .sums = group_power_.data()}) /
                           static_cast<double>(group_first_ - reference_first_);
  const double source_floor =
      power_of(analyses_.back().rounding_decibels + (kBitDecibels * static_cast<double>(spare)) + kFloorOver);
  const double empty_under = std::max(reference * kEmptyShare, source_floor) * static_cast<double>(kLanes);
  const double slope_under = reference * kSlopeShare * static_cast<double>(kLanes);
  std::ptrdiff_t music = -1;  // the highest group that counts
  std::ptrdiff_t near = -1;   // the highest not under the slope's mark
  static_assert(kMostGroups <= std::numeric_limits<std::uint32_t>::digits);
  std::uint32_t heard = 0;  // the groups over the empty mark, a bit each
  for (std::size_t group = 0; group < groups_; ++group) {
    const double power = group_power_.at(group);
    std::uint16_t& empty = channel.empty_for.at(group);
    std::uint16_t& under = channel.under_for.at(group);
    const std::uint32_t bit = std::uint32_t{1} << group;
    if (power >= empty_under) {
      heard |= bit;
    }
    const bool sound =
        (heard & channel.heard & bit) != 0;  // (over the mark in this block and the one before)
    empty = sound ? 0 : static_cast<std::uint16_t>(std::min<unsigned>(empty + 1U, hold_));
    under = power < slope_under ? static_cast<std::uint16_t>(std::min<unsigned>(under + 1U, hold_)) : 0;
    if (empty < hold_) {
      music = static_cast<std::ptrdiff_t>(group);
    }
    if (under < hold_) {
      near = static_cast<std::ptrdiff_t>(group);
    }
  }
  channel.heard = heard;
  if (music + 1 == static_cast<std::ptrdiff_t>(groups_)) {
    // Sound to the top: every analysis to its own, as without following.
    channel.top_hz = ceiling_hz_;
    for (std::size_t index = 0; index < analyses_.size(); ++index) {
      reading_.at(index) = analyses_[index].skew.size();
    }
    return;
  }
  // A cut: the top under the highest group that counts, and past the slope under it.
  const Analysis& long_analysis = analyses_.back();
  const std::ptrdiff_t below = std::max(std::min(near, music), music - kSlopeGroups);
  const std::size_t last =
      std::clamp(below < 0 ? lowest_bin_ : group_first_ + (static_cast<std::size_t>(below + 1) * kLanes) - 1,
                 lowest_bin_, long_analysis.last_bin);
  const double rate = sample_rate_;
  const double top = static_cast<double>(last) * rate / static_cast<double>(long_analysis.length);
  channel.top_hz = static_cast<std::uint32_t>(std::lround(top));
  for (std::size_t index = 0; index < analyses_.size(); ++index) {
    const Analysis& analysis = analyses_[index];
    const std::size_t bin =
        index + 1 == analyses_.size()
            ? last
            : static_cast<std::size_t>(std::floor(top * static_cast<double>(analysis.length) / rate));
    reading_.at(index) = std::clamp(bin, analysis.first_bin, analysis.last_bin) - analysis.first_bin + 1;
  }
}

std::size_t AdaptiveShed::last_band_read() const noexcept {
  const std::size_t last = analyses_.back().first_bin + reading_.back() - 1;
  std::size_t music = 0;
  for (std::size_t index = 0; index < bands_.size() && bands_[index].last <= last; ++index) {
    music = index;
  }
  return music;
}

int AdaptiveShed::over_top_bits() noexcept {
  // From band_levels_ (and target_, shaped), made for this block: the noise in each band over the
  // top, to kHighest, kOverTopUnder under the last band wholly under it - rounding noise as note_noise
  // reads it.
  const std::size_t music = last_band_read();
  const double most = band_levels_[music] - kOverTopUnder - analyses_.back().rounding_decibels;
  int bits = std::numeric_limits<int>::max();
  for (std::size_t index = music + 1; index < bands_.size() && bands_[index].centre < kHighest; ++index) {
    const double shaped = tuning_.shaped ? target_[index] : 0.0;
    bits = std::min(bits, static_cast<int>(std::floor((most - shaped) / kBitDecibels)));
  }
  return bits;
}

void AdaptiveShed::band_levels() noexcept {
  for (std::size_t index = 0; index < bands_.size(); ++index) {
    const Band& band = bands_[index];
    double sum = 0.0;
    for (std::size_t bin = band.first; bin <= std::min(band.last, power_.size() - 1); ++bin) {
      sum += power_[bin];
    }
    band_levels_[index] = decibels(sum / static_cast<double>(band.last - band.first + 1));
  }
}

void AdaptiveShed::make_target() noexcept {
  // The band levels, less the room wanted under each; over 16 kHz more noise than at it. Over the top
  // the analyses read to, a band counts as at least the last band of music less kOverTopUnder: noise
  // may go there as it may under that music, as well as under the band's own sound. Else, over a cut
  // (nothing there), the filter, its log-mean 0, put the noise those bands would not take into the
  // music's: on a 13 kHz cut read to 12 kHz, 15-21 dB under the music from 630 Hz to 4 kHz, against
  // 33-39 unshaped (PEAQ ODG -0.26 against +0.03; 2026-12-27).
  band_levels();
  const bool lowered = reading_.back() < analyses_.back().skew.size() || tuning_.top_hz < kShedTopHz;
  if (lowered) {  // (following a cut, or a lower top set: not the rate's own limit)
    const std::size_t music = last_band_read();
    const double least = band_levels_[music] - kOverTopUnder;
    for (std::size_t index = music + 1; index < bands_.size() && bands_[index].centre < kHighest; ++index) {
      band_levels_[index] = std::max(band_levels_[index], least);
    }
  }
  std::size_t top = 0;
  for (std::size_t index = 0; index < bands_.size(); ++index) {
    target_[index] = band_levels_[index] - bands_[index].room;
    if (bands_[index].centre < kHighest) {
      top = index;
    }
  }
  for (std::size_t index = top + 1; index < bands_.size(); ++index) {
    target_[index] = target_[top] + kAboveHighest;
  }
  for (std::size_t index = 1; index < target_.size(); ++index) {
    target_[index] = std::min(target_[index], target_[index - 1] + kNeighbors);
  }
  for (std::size_t index = target_.size() - 1; index-- > 0;) {
    target_[index] = std::min(target_[index], target_[index + 1] + kNeighbors);
  }
  // Relative to flat noise (its log-mean over frequency 0, as the filter's own is), kept gentle.
  double widths = 0.0;
  for (const Band& band : bands_) {
    widths += band.width;
  }
  constexpr int kPasses = 3;
  for (int pass = 0; pass < kPasses; ++pass) {
    double mean = 0.0;
    for (std::size_t index = 0; index < bands_.size(); ++index) {
      mean += target_[index] * bands_[index].width;
    }
    mean /= widths;
    for (double& level : target_) {
      level = std::clamp(level - mean, -kUnderFlat, kOverFlat);
    }
  }
}

void AdaptiveShed::make_filter(Channel& channel) noexcept {
  // The level on every bin, in dB, straight from each band's centre to the next; the powers, kLanes
  // bins at a time; their autocorrelation by the transform of that even spectrum; the filter whose
  // inverse has it.
  Analysis& long_analysis = analyses_.back();
  const std::size_t length = long_analysis.length;
  const std::span<double> even = std::span(windowed_).first(length);
  for (std::size_t band = 0; band + 1 < bands_.size(); ++band) {
    slopes_[band] = (target_[band + 1] - target_[band]) * bands_[band].reach;
  }
  long_kernels().powers({.bands = bin_bands_.data(),
                         .offsets = bin_offsets_.data(),
                         .levels = target_.data(),
                         .slopes = slopes_.data(),
                         .even = even.data(),
                         .length = length});
  long_analysis.fourier.transform(even, std::span(bins_).first(kOrder + 1));  // (only these are read)
  std::array<double, kOrder + 1> correlation{};
  for (std::size_t lag = 0; lag <= kOrder; ++lag) {
    correlation.at(lag) = bins_[lag].real();
  }
  constexpr double kWhiter = 1.0 + 1e-9;
  correlation[0] *= kWhiter;
  levinson(correlation, channel.filter);
}

void AdaptiveShed::note_noise(unsigned removed, std::uint32_t top_hz) noexcept {
  // Against the band levels make_target read (unshaped, read here), rounding noise as the long
  // analysis reads it in a bin: a step of 1's, 6 dB more a bit removed, and shaped, the target's
  // offset in the band. A band no louder than a step of 1's noise holds nothing to hide more under
  // (a 16-bit source's floor, or silence): left out; so are those over the top it read to.
  if (!tuning_.shaped) {
    band_levels();
  }
  const double unit = analyses_.back().rounding_decibels;
  const double flat = unit + (kBitDecibels * static_cast<double>(removed));
  std::optional<double> closest;
  for (std::size_t index = 0; index < bands_.size(); ++index) {
    const double level = band_levels_[index];
    const double centre = bands_[index].centre;
    if (centre < kMeasuredFrom || centre > kHighest || centre > top_hz || level <= unit) {
      continue;
    }
    const double under = level - flat - (tuning_.shaped ? target_[index] : 0.0);
    closest = std::min(closest.value_or(under), under);
  }
  if (closest) {
    noise_under_ = std::min(noise_under_.value_or(*closest), *closest);
  }
}

unsigned AdaptiveShed::round_block(Channel& channel, std::span<std::int32_t> samples, unsigned bits,
                                   unsigned spare) noexcept {
  static_assert(kOrder % kLanes == 0, "the filter is summed kLanes taps at a time");
  const Level& rules = kLevelRules.at(level_ - 1);
  const auto block = std::span<const double>(signal_).subspan(history_, kBlock);
  const double lowest = -std::ldexp(1.0, static_cast<int>(bits_) - 1);
  const double highest = std::ldexp(1.0, static_cast<int>(bits_) - 1) - 1.0;
  // The taps but the first, one sample further back, and a last of 0: the noise one sample before is
  // what the one before that was being worked out from, so it comes in last, on its own.
  std::array<double, kOrder> older{};
  std::copy(channel.filter.begin() + 1, channel.filter.end(), older.begin());
  std::array<simd::Doubles, kTapGroups> backwards{};
  for (std::size_t group = 0; group < kTapGroups; ++group) {
    for (std::size_t lane = 0; lane < kLanes; ++lane) {
      backwards.at(group).lane[lane] = older.at((group * kLanes) + (kLanes - 1 - lane));
    }
  }
  const RoundVariant rounding = round_variant();
  // Not down to `spare` bits or under: those are zero already, and rounding there would only add the
  // noise fed back from the block before - and bytes, as samples it moves off its steps cost more.
  for (; bits > spare; --bits) {
    // All in steps, from here: a power of two, so exact, and a product, not a quotient, a sample.
    const double step = std::ldexp(1.0, static_cast<int>(bits));
    const double inverse = std::ldexp(1.0, -static_cast<int>(bits));
    const double low = std::ceil(lowest * inverse);
    const double high = std::floor(highest * inverse);
    // The noise fed back, as it was; scaled down with the step when that falls (louder noise from a
    // coarser block would otherwise run on into a quieter one). Before it, one more of 0 (`older`'s
    // last tap reaches it).
    const double scale = std::min(1.0, step / channel.step) * inverse;
    noise_[0] = 0.0;
    for (std::size_t k = 0; k < kOrder; ++k) {
      noise_[k + 1] = channel.noise.at(k) * scale;
    }
    const unsigned clips = rounding({.block = block.data(),
                                     .backwards = backwards.data(),
                                     .newest = channel.filter[0],
                                     .inverse = inverse,
                                     .low = low,
                                     .high = high,
                                     .noise = noise_.data(),
                                     .rounded = rounded_.data()});
    if (clips <= rules.clips) {
      std::ranges::transform(std::span(noise_).last(kOrder), channel.noise.begin(),
                             [step](double noise) { return noise * step; });
      channel.step = step;
      std::ranges::transform(rounded_, samples.begin(),
                             [step](double value) { return static_cast<std::int32_t>(value * step); });
      return bits;
    }
  }
  channel.noise.fill(0.0);
  channel.step = 1.0;
  return spare;
}

}  // namespace foc::sound
