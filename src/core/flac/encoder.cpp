#include "encoder.h"

#include "../attributes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

namespace foc {
namespace {

constexpr unsigned kBitsPerByte = 8;
constexpr unsigned kMaxLpcOrder = 8;
constexpr unsigned kMaxFixedOrder = 4;
constexpr unsigned kMaxPartitionOrder = 4;
constexpr std::size_t kMaxPartitions = std::size_t{1} << kMaxPartitionOrder;

// ---------------------------------------------------------------- bits

// Appends bits, most significant first, to a byte vector.
class BitWriter {
 public:
  explicit BitWriter(std::vector<std::byte>& out FOC_LIFETIMEBOUND) : out_(out) {}

  // The low `count` bits of `value` (count <= 32).
  void put(std::uint64_t value, unsigned count) {
    constexpr unsigned kMaxCount = 32;
    if (count == 0) {
      return;
    }
    if (count < kMaxCount + kMaxCount) {
      value &= (std::uint64_t{1} << count) - 1;
    }
    accumulator_ = (accumulator_ << count) | value;
    held_ += count;
    while (held_ >= kBitsPerByte) {
      held_ -= kBitsPerByte;
      out_.push_back(static_cast<std::byte>((accumulator_ >> held_) & kByteMask));
    }
  }

  void put_signed(std::int64_t value, unsigned count) { put(static_cast<std::uint64_t>(value), count); }

  // `zeros` zero bits and then a one.
  void put_unary(std::uint32_t zeros) {
    constexpr std::uint32_t kChunk = 24;
    while (zeros >= kChunk) {
      put(0, kChunk);
      zeros -= kChunk;
    }
    put(1, zeros + 1);
  }

  void align() {
    if (held_ != 0) {
      put(0, kBitsPerByte - held_);
    }
  }

 private:
  static constexpr std::uint64_t kByteMask = 0xFF;
  std::vector<std::byte>&
      out_;  // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): a short-lived writer
  std::uint64_t accumulator_ = 0;
  unsigned held_ = 0;  // bits in the accumulator not yet written out (< 8 between calls)
};

// CRC-8, polynomial x^8 + x^2 + x + 1, over the frame header.
std::uint8_t crc8(std::span<const std::byte> data) {
  constexpr unsigned kPolynomial = 0x07;
  constexpr unsigned kTopBit = 0x80;
  constexpr unsigned kMask = 0xFF;
  unsigned crc = 0;
  for (const std::byte byte : data) {
    crc ^= std::to_integer<unsigned>(byte);
    for (unsigned bit = 0; bit < kBitsPerByte; ++bit) {
      crc = (crc & kTopBit) != 0 ? ((crc << 1U) ^ kPolynomial) & kMask : (crc << 1U) & kMask;
    }
  }
  return static_cast<std::uint8_t>(crc);
}

// CRC-16, polynomial x^16 + x^15 + x^2 + 1, over the whole frame.
std::uint16_t crc16(std::span<const std::byte> data) {
  constexpr unsigned kPolynomial = 0x8005;
  constexpr unsigned kTopBit = 0x8000;
  constexpr unsigned kMask = 0xFFFF;
  unsigned crc = 0;
  for (const std::byte byte : data) {
    crc ^= std::to_integer<unsigned>(byte) << kBitsPerByte;
    for (unsigned bit = 0; bit < kBitsPerByte; ++bit) {
      crc = (crc & kTopBit) != 0 ? ((crc << 1U) ^ kPolynomial) & kMask : (crc << 1U) & kMask;
    }
  }
  return static_cast<std::uint16_t>(crc);
}

// ---------------------------------------------------------------- residual coding

// Zig-zag: 0, -1, 1, -2, 2 ... become 0, 1, 2, 3, 4 ...
std::uint32_t fold(std::int32_t residual) {
  constexpr std::uint32_t kAllOnes = 0xFFFFFFFF;
  return (static_cast<std::uint32_t>(residual) << 1U) ^ (residual < 0 ? kAllOnes : 0U);
}

// value / 2^amount rounded towards minus infinity: the format defines prediction and
// mid/side with exactly this arithmetic shift.
constexpr std::int64_t shift_down(std::int64_t value, unsigned amount) {
  return value >> amount;  // NOLINT(bugprone-signed-bitwise): arithmetic shift is the point
}

constexpr bool fits_residual(std::int64_t value) {
  return value > std::numeric_limits<std::int32_t>::min() &&
         value <= std::numeric_limits<std::int32_t>::max();
}

// How a block's residual is split into partitions, each with its own Rice parameter.
struct RicePlan {
  unsigned partition_order = 0;
  std::array<std::uint8_t, kMaxPartitions> parameters{};
  std::uint64_t bits = 0;  // estimated, including the parameters themselves
};

// The Rice parameter that suits `count` values summing (folded) to `sum`, and what
// they would then cost, to within a bit or so per value.
std::pair<unsigned, std::uint64_t> best_parameter(std::uint64_t sum, std::uint64_t count,
                                                  unsigned max_parameter) {
  if (count == 0) {
    return {0, 0};
  }
  unsigned parameter = 0;
  while (parameter < max_parameter && (count << (parameter + 1)) <= sum) {
    ++parameter;
  }
  const auto cost = [sum, count](unsigned candidate) {
    return (count * (candidate + 1)) + (sum >> candidate);
  };
  std::uint64_t bits = cost(parameter);
  if (parameter < max_parameter && cost(parameter + 1) < bits) {
    ++parameter;
    bits = cost(parameter);
  }
  return {parameter, bits};
}

// `residual` holds block_size - predictor_order values.
RicePlan plan_rice(std::span<const std::int32_t> residual, std::size_t block_size, unsigned predictor_order,
                   unsigned parameter_bits) {
  const unsigned max_parameter = (1U << parameter_bits) - 2;  // the all-ones value is an escape code
  RicePlan best;
  best.bits = std::numeric_limits<std::uint64_t>::max();
  for (unsigned order = 0; order <= kMaxPartitionOrder; ++order) {
    const std::size_t partitions = std::size_t{1} << order;
    if (block_size % partitions != 0 || (block_size >> order) <= predictor_order) {
      break;
    }
    const std::size_t per_partition = block_size >> order;
    RicePlan plan;
    plan.partition_order = order;
    std::size_t position = 0;
    for (std::size_t partition = 0; partition < partitions; ++partition) {
      const std::size_t count = partition == 0 ? per_partition - predictor_order : per_partition;
      std::uint64_t sum = 0;
      for (const std::int32_t value : residual.subspan(position, count)) {
        sum += fold(value);
      }
      position += count;
      const auto [parameter, bits] = best_parameter(sum, count, max_parameter);
      plan.parameters.at(partition) = static_cast<std::uint8_t>(parameter);
      plan.bits += bits + parameter_bits;
    }
    if (plan.bits < best.bits) {
      best = plan;
    }
  }
  return best;
}

// ---------------------------------------------------------------- one channel of one block

enum class Kind : std::uint8_t { Constant, Verbatim, Fixed, Lpc };

struct Subframe {
  Kind kind = Kind::Verbatim;
  unsigned order = 0;
  unsigned precision = 0;  // LPC: bits per coefficient
  int shift = 0;           // LPC: right shift applied to the prediction
  std::array<std::int32_t, kMaxLpcOrder> coefficients{};
  std::vector<std::int32_t> residual;
  RicePlan rice;
  std::uint64_t bits = 0;  // estimated size, for choosing between candidates
};

constexpr std::uint64_t kSubframeHeaderBits = 8;
constexpr std::uint64_t kResidualHeaderBits = 6;  // coding method and partition order

// The classic fixed predictors of order 0..4; picks the one with the smallest
// residual, as the reference encoder does.
Subframe fixed_subframe(std::span<const std::int32_t> samples, unsigned bits_per_sample,
                        unsigned parameter_bits) {
  const std::size_t count = samples.size();
  std::array<std::uint64_t, kMaxFixedOrder + 1> totals{};
  std::array<std::int64_t, kMaxFixedOrder + 1> last{};  // last[k]: previous difference of order k
  for (std::size_t index = 0; index < count; ++index) {
    std::int64_t difference = samples[index];
    for (unsigned order = 0; order <= kMaxFixedOrder; ++order) {
      if (index >= order) {
        totals.at(order) += static_cast<std::uint64_t>(difference < 0 ? -difference : difference);
      }
      const std::int64_t next = difference - last.at(order);
      last.at(order) = difference;
      difference = next;
    }
  }
  unsigned best = 0;
  for (unsigned order = 1; order <= kMaxFixedOrder && order < count; ++order) {
    if (totals.at(order) < totals.at(best)) {
      best = order;
    }
  }

  Subframe subframe;
  subframe.kind = Kind::Fixed;
  subframe.order = best;
  subframe.residual.reserve(count - best);
  for (std::size_t index = best; index < count; ++index) {
    // Binomial weights of the order-`best` difference.
    constexpr std::array<std::array<std::int64_t, kMaxFixedOrder>, kMaxFixedOrder + 1> kWeights{
        {{0, 0, 0, 0}, {1, 0, 0, 0}, {2, -1, 0, 0}, {3, -3, 1, 0}, {4, -6, 4, -1}}};
    std::int64_t prediction = 0;
    for (unsigned tap = 0; tap < best; ++tap) {
      prediction += kWeights.at(best).at(tap) * samples[index - 1 - tap];
    }
    const std::int64_t residual = samples[index] - prediction;
    if (!fits_residual(residual)) {
      subframe.bits = std::numeric_limits<std::uint64_t>::max();  // cannot be coded; never chosen
      return subframe;
    }
    subframe.residual.push_back(static_cast<std::int32_t>(residual));
  }
  subframe.rice = plan_rice(subframe.residual, count, best, parameter_bits);
  subframe.bits = kSubframeHeaderBits + (std::uint64_t{best} * bits_per_sample) + kResidualHeaderBits +
                  subframe.rice.bits;
  return subframe;
}

// Bits per coefficient, following the reference encoder's defaults for this block size.
unsigned coefficient_precision(unsigned bits_per_sample) {
  constexpr unsigned kFor16Bit = 12;
  constexpr unsigned kForMore = 14;
  constexpr unsigned kSixteen = 16;
  return bits_per_sample <= kSixteen + 1 ? kFor16Bit : kForMore;
}

// The predictors of every order up to the maximum that fit a block, with the squared
// error each is expected to leave.
struct Predictors {
  std::array<std::array<double, kMaxLpcOrder>, kMaxLpcOrder> coefficients{};  // [order - 1][tap]
  std::array<double, kMaxLpcOrder> errors{};
  unsigned orders = 0;  // how many of them are usable
};

// Autocorrelation of the windowed block, then Levinson-Durbin. Nothing usable comes
// back for a silent block.
Predictors fit_predictors(std::span<const std::int32_t> samples, std::span<const double> window) {
  const std::size_t count = samples.size();
  std::vector<double> windowed(count);
  for (std::size_t index = 0; index < count; ++index) {
    windowed[index] = static_cast<double>(samples[index]) * window[index];
  }
  std::array<double, kMaxLpcOrder + 1> autocorrelation{};
  for (unsigned lag = 0; lag <= kMaxLpcOrder; ++lag) {
    double sum = 0.0;
    for (std::size_t index = lag; index < count; ++index) {
      sum += windowed[index] * windowed[index - lag];
    }
    autocorrelation.at(lag) = sum;
  }
  Predictors result;
  if (autocorrelation.at(0) <= 0.0) {
    return result;
  }
  // After step i, `working` holds the order-(i+1) predictor (with the opposite sign)
  // and `error` its expected squared error.
  std::array<double, kMaxLpcOrder> working{};
  double error = autocorrelation.at(0);
  for (unsigned step = 0; step < kMaxLpcOrder; ++step) {
    double reflection = -autocorrelation.at(step + 1);
    for (unsigned tap = 0; tap < step; ++tap) {
      reflection -= working.at(tap) * autocorrelation.at(step - tap);
    }
    reflection /= error;
    working.at(step) = reflection;
    for (unsigned tap = 0; tap < step / 2; ++tap) {
      const double low = working.at(tap);
      working.at(tap) += reflection * working.at(step - 1 - tap);
      working.at(step - 1 - tap) += reflection * low;
    }
    if (step % 2 == 1) {
      working.at(step / 2) += working.at(step / 2) * reflection;
    }
    error *= 1.0 - (reflection * reflection);
    for (unsigned tap = 0; tap <= step; ++tap) {
      result.coefficients.at(step).at(tap) = -working.at(tap);
    }
    result.errors.at(step) = error;
    result.orders = step + 1;
    if (!(error > 0.0)) {
      break;  // perfectly predictable (or numerically exhausted): higher orders add nothing
    }
  }
  return result;
}

// The order with the smallest expected size: the residual's expected bits per sample
// for that prediction error, plus what the warm-up samples and coefficients cost.
unsigned choose_order(const Predictors& predictors, std::size_t count, unsigned bits_per_sample,
                      unsigned precision) {
  unsigned order = 1;
  double smallest = std::numeric_limits<double>::max();
  for (unsigned candidate = 1; candidate <= predictors.orders; ++candidate) {
    const double scaled = 0.5 * std::numbers::ln2 * std::numbers::ln2 * predictors.errors.at(candidate - 1) /
                          static_cast<double>(count);
    const double per_sample = scaled > 1.0 ? 0.5 * std::log2(scaled) : 0.0;
    const double total = (per_sample * static_cast<double>(count - candidate)) +
                         (static_cast<double>(candidate) * static_cast<double>(bits_per_sample + precision));
    if (total < smallest) {
      smallest = total;
      order = candidate;
    }
  }
  return order;
}

// Turns a predictor into the integers the stream carries: the largest coefficient
// decides the shift, and each coefficient's rounding error is carried into the next.
// False if the predictor cannot be represented.
bool quantise(std::span<const double> predictor, unsigned precision, Subframe& subframe) {
  constexpr int kMaxShift = 15;
  double largest = 0.0;
  for (const double coefficient : predictor) {
    largest = std::max(largest, std::fabs(coefficient));
  }
  if (!(largest > 0.0)) {
    return false;
  }
  int exponent = 0;
  (void)std::frexp(largest, &exponent);
  // One bit of the precision is the sign, so the largest magnitude that fits is
  // 2^(precision - 1); `largest` is below 2^exponent.
  const int shift = std::min(static_cast<int>(precision) - 1 - exponent, kMaxShift);
  if (shift < 0) {
    return false;
  }
  subframe.precision = precision;
  subframe.shift = shift;
  const auto highest = static_cast<std::int64_t>((std::uint64_t{1} << (precision - 1)) - 1);
  const std::int64_t lowest = -highest - 1;
  double carried = 0.0;
  for (std::size_t tap = 0; tap < predictor.size(); ++tap) {
    carried += std::ldexp(predictor[tap], shift);
    const std::int64_t quantised = std::clamp<std::int64_t>(std::llround(carried), lowest, highest);
    carried -= static_cast<double>(quantised);
    subframe.coefficients.at(tap) = static_cast<std::int32_t>(quantised);
  }
  return true;
}

// Linear prediction fitted to this block. Unusable (never chosen) if the block gives
// nothing to work with or the result cannot be coded.
Subframe lpc_subframe(std::span<const std::int32_t> samples, std::span<const double> window,
                      unsigned bits_per_sample, unsigned parameter_bits) {
  constexpr std::uint64_t kLpcHeaderBits = 9;  // precision and shift
  Subframe subframe;
  subframe.kind = Kind::Lpc;
  subframe.bits = std::numeric_limits<std::uint64_t>::max();
  const std::size_t count = samples.size();
  if (count != window.size() || count <= std::size_t{kMaxLpcOrder} * 2) {
    return subframe;
  }
  const Predictors predictors = fit_predictors(samples, window);
  if (predictors.orders == 0) {
    return subframe;
  }
  const unsigned precision = coefficient_precision(bits_per_sample);
  const unsigned order = choose_order(predictors, count, bits_per_sample, precision);
  subframe.order = order;
  if (!quantise(std::span(predictors.coefficients.at(order - 1)).first(order), precision, subframe)) {
    return subframe;
  }
  subframe.residual.reserve(count - order);
  for (std::size_t index = order; index < count; ++index) {
    std::int64_t prediction = 0;
    for (unsigned tap = 0; tap < order; ++tap) {
      prediction += std::int64_t{subframe.coefficients.at(tap)} * samples[index - 1 - tap];
    }
    const std::int64_t residual =
        samples[index] - shift_down(prediction, static_cast<unsigned>(subframe.shift));
    if (!fits_residual(residual)) {
      return subframe;
    }
    subframe.residual.push_back(static_cast<std::int32_t>(residual));
  }
  subframe.rice = plan_rice(subframe.residual, count, order, parameter_bits);
  subframe.bits = kSubframeHeaderBits + (std::uint64_t{order} * bits_per_sample) + kLpcHeaderBits +
                  (std::uint64_t{order} * precision) + kResidualHeaderBits + subframe.rice.bits;
  return subframe;
}

// The cheapest way to code one channel of one block.
Subframe best_subframe(std::span<const std::int32_t> samples, std::span<const double> window,
                       unsigned bits_per_sample) {
  constexpr unsigned kSixteen = 16;
  constexpr unsigned kRiceParameterBits = 4;
  constexpr unsigned kRice2ParameterBits = 5;
  const unsigned parameter_bits = bits_per_sample <= kSixteen ? kRiceParameterBits : kRice2ParameterBits;

  if (std::ranges::all_of(samples,
                          [first = samples.front()](std::int32_t sample) { return sample == first; })) {
    Subframe constant;
    constant.kind = Kind::Constant;
    constant.bits = kSubframeHeaderBits + bits_per_sample;
    return constant;
  }
  Subframe best;
  best.kind = Kind::Verbatim;
  best.bits = kSubframeHeaderBits + (std::uint64_t{bits_per_sample} * samples.size());
  if (Subframe fixed = fixed_subframe(samples, bits_per_sample, parameter_bits); fixed.bits < best.bits) {
    best = std::move(fixed);
  }
  if (Subframe lpc = lpc_subframe(samples, window, bits_per_sample, parameter_bits); lpc.bits < best.bits) {
    best = std::move(lpc);
  }
  return best;
}

void write_residual(BitWriter& bits, const Subframe& subframe, std::size_t block_size,
                    unsigned bits_per_sample) {
  constexpr unsigned kSixteen = 16;
  const bool rice2 = bits_per_sample > kSixteen;
  const unsigned parameter_bits = rice2 ? 5 : 4;
  bits.put(rice2 ? 1 : 0, 2);
  bits.put(subframe.rice.partition_order, 4);
  const std::size_t partitions = std::size_t{1} << subframe.rice.partition_order;
  const std::size_t per_partition = block_size >> subframe.rice.partition_order;
  std::size_t position = 0;
  for (std::size_t partition = 0; partition < partitions; ++partition) {
    const unsigned parameter = subframe.rice.parameters.at(partition);
    bits.put(parameter, parameter_bits);
    const std::size_t count = partition == 0 ? per_partition - subframe.order : per_partition;
    for (const std::int32_t value : std::span(subframe.residual).subspan(position, count)) {
      const std::uint32_t folded = fold(value);
      bits.put_unary(folded >> parameter);
      bits.put(folded, parameter);
    }
    position += count;
  }
}

void write_subframe(BitWriter& bits, const Subframe& subframe, std::span<const std::int32_t> samples,
                    unsigned bits_per_sample) {
  constexpr unsigned kTypeConstant = 0;
  constexpr unsigned kTypeVerbatim = 1;
  constexpr unsigned kTypeFixed = 8;
  constexpr unsigned kTypeLpc = 32;
  constexpr unsigned kTypeBits = 6;
  bits.put(0, 1);  // padding
  switch (subframe.kind) {
    case Kind::Constant:
      bits.put(kTypeConstant, kTypeBits);
      bits.put(0, 1);  // no wasted bits
      bits.put_signed(samples.front(), bits_per_sample);
      return;
    case Kind::Verbatim:
      bits.put(kTypeVerbatim, kTypeBits);
      bits.put(0, 1);
      for (const std::int32_t sample : samples) {
        bits.put_signed(sample, bits_per_sample);
      }
      return;
    case Kind::Fixed:
      bits.put(kTypeFixed | subframe.order, kTypeBits);
      bits.put(0, 1);
      for (const std::int32_t sample : samples.first(subframe.order)) {
        bits.put_signed(sample, bits_per_sample);
      }
      break;
    case Kind::Lpc:
      bits.put(kTypeLpc | (subframe.order - 1), kTypeBits);
      bits.put(0, 1);
      for (const std::int32_t sample : samples.first(subframe.order)) {
        bits.put_signed(sample, bits_per_sample);
      }
      bits.put(subframe.precision - 1, 4);
      bits.put_signed(subframe.shift, 5);
      for (unsigned tap = 0; tap < subframe.order; ++tap) {
        bits.put_signed(subframe.coefficients.at(tap), subframe.precision);
      }
      break;
  }
  write_residual(bits, subframe, samples.size(), bits_per_sample);
}

// ---------------------------------------------------------------- frame header

unsigned sample_rate_code(std::uint32_t sample_rate) {
  constexpr std::array<std::pair<std::uint32_t, unsigned>, 11> kCodes{{{88200, 1},
                                                                       {176400, 2},
                                                                       {192000, 3},
                                                                       {8000, 4},
                                                                       {16000, 5},
                                                                       {22050, 6},
                                                                       {24000, 7},
                                                                       {32000, 8},
                                                                       {44100, 9},
                                                                       {48000, 10},
                                                                       {96000, 11}}};
  const auto found = std::ranges::find(kCodes, sample_rate, &std::pair<std::uint32_t, unsigned>::first);
  return found != kCodes.end() ? found->second : 0;  // 0: "see the stream header"
}

// The frame number, in the UTF-8-like variable-length form the format uses.
void write_frame_number(BitWriter& bits, std::uint32_t number) {
  constexpr unsigned kContinuationBits = 6;
  constexpr unsigned kContinuationMark = 0x80;
  constexpr unsigned kContinuationMask = 0x3F;
  constexpr std::uint32_t kOneByteLimit = 0x80;
  if (number < kOneByteLimit) {
    bits.put(number, kBitsPerByte);
    return;
  }
  // Number of continuation bytes: 1 for up to 11 bits, then one more per 5 bits.
  constexpr unsigned kFirstPayload = 11;
  constexpr unsigned kPayloadStep = 5;
  unsigned extra = 1;
  while (extra < kPayloadStep && (number >> (kFirstPayload + ((extra - 1) * kPayloadStep))) != 0) {
    ++extra;
  }
  const unsigned lead_mark = (0xFF00U >> (extra + 1)) & 0xFFU;  // extra + 1 one-bits, then a zero
  bits.put(lead_mark | (number >> (extra * kContinuationBits)), kBitsPerByte);
  for (unsigned index = extra; index-- > 0;) {
    bits.put(kContinuationMark | ((number >> (index * kContinuationBits)) & kContinuationMask), kBitsPerByte);
  }
}

}  // namespace

FlacEncoder::FlacEncoder(const Format& format)
    : format_(format), pending_(format.channels), window_(kBlockSize) {
  // A Tukey window with half its length tapered: the reference encoder's default.
  constexpr double kTaperedShare = 0.5;
  std::ranges::fill(window_, 1.0);
  const auto taper = static_cast<std::ptrdiff_t>((kTaperedShare / 2.0) * static_cast<double>(kBlockSize)) - 1;
  for (std::ptrdiff_t index = 0; index <= taper; ++index) {
    const double value =
        0.5 - (0.5 * std::cos(std::numbers::pi * static_cast<double>(index) / static_cast<double>(taper)));
    window_.at(static_cast<std::size_t>(index)) = value;
    window_.at(kBlockSize - 1 - static_cast<std::size_t>(index)) = value;
  }
}

std::vector<std::byte> FlacEncoder::stream_header() const {
  constexpr unsigned kLastBlockOfTypeStreamInfo = 0x80;
  constexpr unsigned kStreamInfoLength = 34;
  constexpr unsigned kLengthBits = 24;
  constexpr unsigned kBlockSizeBits = 16;
  constexpr unsigned kFrameSizeBits = 24;
  constexpr unsigned kSampleRateBits = 20;
  constexpr unsigned kChannelBits = 3;
  constexpr unsigned kSampleSizeBits = 5;
  constexpr unsigned kWordBits = 32;
  constexpr unsigned kTotalSamplesHighBits = 4;  // of 36
  constexpr unsigned kMd5Words = 4;
  std::vector<std::byte> out;
  for (const char letter : {'f', 'L', 'a', 'C'}) {
    out.push_back(static_cast<std::byte>(letter));
  }
  BitWriter bits(out);
  bits.put(kLastBlockOfTypeStreamInfo, kBitsPerByte);
  bits.put(kStreamInfoLength, kLengthBits);
  bits.put(kBlockSize, kBlockSizeBits);  // minimum block size
  bits.put(kBlockSize, kBlockSizeBits);  // maximum block size
  bits.put(0, kFrameSizeBits);           // minimum frame size: unknown
  bits.put(0, kFrameSizeBits);           // maximum frame size: unknown
  bits.put(format_.sample_rate, kSampleRateBits);
  bits.put(format_.channels - 1U, kChannelBits);
  bits.put(format_.bits_per_sample - 1U, kSampleSizeBits);
  bits.put(0, kTotalSamplesHighBits);  // total samples: unknown (a live stream)
  bits.put(0, kWordBits);
  for (unsigned word = 0; word < kMd5Words; ++word) {
    bits.put(0, kWordBits);  // MD5 of the audio: not computed
  }
  return out;
}

void FlacEncoder::write(std::span<const std::int32_t> interleaved, std::vector<std::byte>& out) {
  const std::size_t channels = format_.channels;
  std::size_t position = 0;
  while (position + channels <= interleaved.size()) {
    for (std::size_t channel = 0; channel < channels; ++channel) {
      pending_.at(channel).push_back(interleaved[position + channel]);
    }
    position += channels;
    if (pending_.front().size() == kBlockSize) {
      encode_block(kBlockSize, out);
    }
  }
}

void FlacEncoder::finish(std::vector<std::byte>& out) {
  if (!pending_.front().empty()) {
    encode_block(pending_.front().size(), out);
  }
}

void FlacEncoder::encode_block(std::size_t frames, std::vector<std::byte>& out) {
  constexpr unsigned kSync = 0x3FFE;
  constexpr unsigned kSyncBits = 14;
  constexpr unsigned kBlockSize4096 = 12;
  constexpr unsigned kBlockSize8Bit = 6;
  constexpr unsigned kBlockSize16Bit = 7;
  constexpr std::size_t kEightBitLimit = 256;
  constexpr unsigned kSixteen = 16;
  constexpr unsigned kSampleSize16 = 4;
  constexpr unsigned kSampleSize24 = 6;
  constexpr unsigned kLeftSide = 8;
  constexpr unsigned kSideRight = 9;
  constexpr unsigned kMidSide = 10;

  const unsigned bits_per_sample = format_.bits_per_sample;
  const std::span<const double> window =
      frames == kBlockSize ? std::span<const double>(window_) : std::span<const double>{};

  // Candidate channels. For stereo: left, right, mid and side; the frame uses the
  // cheapest pair that still lets the decoder rebuild left and right.
  struct Channel {
    std::span<const std::int32_t> samples;
    unsigned bits_per_sample = 0;
    Subframe subframe;
  };
  std::vector<std::int32_t> mid;
  std::vector<std::int32_t> side;
  std::vector<Channel> channels;
  channels.reserve(pending_.size() + 2);
  for (const std::vector<std::int32_t>& samples : pending_) {
    channels.push_back(
        {.samples = std::span(samples).first(frames), .bits_per_sample = bits_per_sample, .subframe = {}});
  }
  unsigned assignment = format_.channels - 1U;  // independent channels
  if (format_.channels == 2) {
    mid.resize(frames);
    side.resize(frames);
    for (std::size_t index = 0; index < frames; ++index) {
      const std::int64_t left = pending_.at(0).at(index);
      const std::int64_t right = pending_.at(1).at(index);
      mid.at(index) = static_cast<std::int32_t>(shift_down(left + right, 1));
      side.at(index) = static_cast<std::int32_t>(left - right);
    }
    channels.push_back(
        {.samples = std::span<const std::int32_t>(mid), .bits_per_sample = bits_per_sample, .subframe = {}});
    channels.push_back({.samples = std::span<const std::int32_t>(side),
                        .bits_per_sample = bits_per_sample + 1,
                        .subframe = {}});
  }
  for (Channel& channel : channels) {
    channel.subframe = best_subframe(channel.samples, window, channel.bits_per_sample);
  }
  std::array<std::size_t, 2> chosen{0, 1};
  if (format_.channels == 2) {
    constexpr std::size_t kLeft = 0;
    constexpr std::size_t kRight = 1;
    constexpr std::size_t kMid = 2;
    constexpr std::size_t kSide = 3;
    struct Option {
      unsigned assignment;
      std::array<std::size_t, 2> channels;
    };
    const std::array<Option, 4> options{{{.assignment = 1, .channels = {kLeft, kRight}},
                                         {.assignment = kLeftSide, .channels = {kLeft, kSide}},
                                         {.assignment = kSideRight, .channels = {kSide, kRight}},
                                         {.assignment = kMidSide, .channels = {kMid, kSide}}}};
    std::uint64_t smallest = std::numeric_limits<std::uint64_t>::max();
    for (const Option& option : options) {
      const std::uint64_t total =
          channels.at(option.channels.at(0)).subframe.bits + channels.at(option.channels.at(1)).subframe.bits;
      if (total < smallest) {
        smallest = total;
        assignment = option.assignment;
        chosen = option.channels;
      }
    }
  }

  std::vector<std::byte> frame;
  BitWriter bits(frame);
  bits.put(kSync, kSyncBits);
  bits.put(0, 1);  // reserved
  bits.put(0, 1);  // fixed block size: frames are numbered
  unsigned block_code = kBlockSize4096;
  if (frames != kBlockSize) {
    block_code = frames <= kEightBitLimit ? kBlockSize8Bit : kBlockSize16Bit;
  }
  bits.put(block_code, 4);
  bits.put(sample_rate_code(format_.sample_rate), 4);
  bits.put(assignment, 4);
  bits.put(bits_per_sample == kSixteen ? kSampleSize16 : kSampleSize24, 3);
  bits.put(0, 1);  // reserved
  write_frame_number(bits, frame_number_);
  if (block_code == kBlockSize8Bit) {
    bits.put(frames - 1, kBitsPerByte);
  } else if (block_code == kBlockSize16Bit) {
    bits.put(frames - 1, kSixteen);
  }
  bits.put(crc8(frame), kBitsPerByte);

  const std::size_t count = format_.channels == 2 ? 2 : format_.channels;
  for (std::size_t index = 0; index < count; ++index) {
    const Channel& channel = channels.at(format_.channels == 2 ? chosen.at(index) : index);
    write_subframe(bits, channel.subframe, channel.samples, channel.bits_per_sample);
  }
  bits.align();
  bits.put(crc16(frame), kSixteen);

  out.insert(out.end(), frame.begin(), frame.end());
  ++frame_number_;
  for (std::vector<std::int32_t>& samples : pending_) {
    samples.erase(samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(frames));
  }
}

}  // namespace foc
