#include "encoder.h"

#include <WinSock2.h>

#include <Windows.h>

#include "../attributes.h"
#include "../simd/simd.h"
#include "../sync.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <utility>
#include <vector>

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
    if (count == 0) {
      return;
    }
    accumulator_ = (accumulator_ << count) | (value & ((std::uint64_t{1} << count) - 1));
    held_ += count;
    if (held_ >= kWordBits) {
      // Four bytes at once: far fewer trips through the vector than a byte at a time.
      held_ -= kWordBits;
      const auto word = static_cast<std::uint32_t>(accumulator_ >> held_);
      const std::array<std::byte, 4> bytes{
          static_cast<std::byte>(word >> 24U), static_cast<std::byte>((word >> 16U) & kByteMask),
          static_cast<std::byte>((word >> 8U) & kByteMask), static_cast<std::byte>(word & kByteMask)};
      out_.insert(out_.end(), bytes.begin(), bytes.end());
    }
  }

  void put_signed(std::int64_t value, unsigned count) { put(static_cast<std::uint64_t>(value), count); }

  // One Rice-coded value: `quotient` zero bits, a one, then the low `parameter` bits
  // of `value`. Short codes - nearly all of them - go out in a single step.
  void put_rice(std::uint32_t value, unsigned parameter) {
    const std::uint32_t quotient = value >> parameter;
    if (quotient + 1 + parameter <= kWordBits) {
      put((std::uint64_t{1} << parameter) | (value & ((std::uint32_t{1} << parameter) - 1)),
          quotient + 1 + parameter);
      return;
    }
    constexpr std::uint32_t kChunk = 24;
    std::uint32_t zeros = quotient;
    while (zeros >= kChunk) {
      put(0, kChunk);
      zeros -= kChunk;
    }
    put(1, zeros + 1);
    put(value, parameter);
  }

  // Zero bits up to the next byte boundary, and everything written out.
  void align() {
    const unsigned partial = held_ % kBitsPerByte;
    if (partial != 0) {
      accumulator_ <<= kBitsPerByte - partial;
      held_ += kBitsPerByte - partial;
    }
    flush_bytes();
  }

  // Whole bytes held back so far, written out. The writer must be byte-aligned.
  void flush_bytes() {
    while (held_ >= kBitsPerByte) {
      held_ -= kBitsPerByte;
      out_.push_back(static_cast<std::byte>((accumulator_ >> held_) & kByteMask));
    }
  }

 private:
  static constexpr std::uint64_t kByteMask = 0xFF;
  static constexpr unsigned kWordBits = 32;
  std::vector<std::byte>&
      out_;  // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): a short-lived writer
  std::uint64_t accumulator_ = 0;
  unsigned held_ = 0;  // bits in the accumulator not yet written out (< 32 between calls)
};

// One table entry per byte value for a CRC of `Bits` bits with the given polynomial,
// most significant bit first.
template <unsigned Bits>
constexpr std::array<std::uint16_t, 256> make_crc_table(unsigned polynomial) {
  const unsigned top = 1U << (Bits - 1);
  const unsigned mask = (1U << Bits) - 1;
  std::array<std::uint16_t, 256> table{};
  for (unsigned value = 0; value < table.size(); ++value) {
    unsigned crc = value << (Bits - kBitsPerByte);
    for (unsigned bit = 0; bit < kBitsPerByte; ++bit) {
      crc = (crc & top) != 0 ? ((crc << 1U) ^ polynomial) & mask : (crc << 1U) & mask;
    }
    table.at(value) = static_cast<std::uint16_t>(crc);
  }
  return table;
}

constexpr unsigned kByteValueMask = 0xFF;

// CRC-8, polynomial x^8 + x^2 + x + 1, over the frame header.
std::uint8_t crc8(std::span<const std::byte> data) {
  constexpr unsigned kPolynomial = 0x07;
  static constexpr std::array<std::uint16_t, 256> kTable = make_crc_table<8>(kPolynomial);
  unsigned crc = 0;
  for (const std::byte byte : data) {
    crc = kTable.at((crc ^ std::to_integer<unsigned>(byte)) & kByteValueMask);
  }
  return static_cast<std::uint8_t>(crc);
}

// CRC-16, polynomial x^16 + x^15 + x^2 + 1, over the whole frame. Every byte the
// encoder produces passes through here, so it takes two bytes per step: a CRC is
// linear, so the effect of the first byte carried through the second can be looked
// up in a second table.
std::uint16_t crc16(std::span<const std::byte> data) {
  constexpr unsigned kPolynomial = 0x8005;
  constexpr unsigned kMask = 0xFFFF;
  static constexpr std::array<std::uint16_t, 256> kTable = make_crc_table<16>(kPolynomial);
  static constexpr std::array<std::uint16_t, 256> kTableAhead = [] {
    std::array<std::uint16_t, 256> ahead{};
    for (std::size_t value = 0; value < ahead.size(); ++value) {
      const unsigned once = kTable.at(value);
      ahead.at(value) =
          static_cast<std::uint16_t>(((once << kBitsPerByte) & kMask) ^ kTable.at(once >> kBitsPerByte));
    }
    return ahead;
  }();
  unsigned crc = 0;
  std::size_t index = 0;
  for (; index + 1 < data.size(); index += 2) {
    crc = kTableAhead.at(((crc >> kBitsPerByte) ^ std::to_integer<unsigned>(data[index])) & kByteValueMask) ^
          kTable.at((crc ^ std::to_integer<unsigned>(data[index + 1])) & kByteValueMask);
  }
  if (index < data.size()) {
    crc = ((crc << kBitsPerByte) & kMask) ^
          kTable.at(((crc >> kBitsPerByte) ^ std::to_integer<unsigned>(data[index])) & kByteValueMask);
  }
  return static_cast<std::uint16_t>(crc);
}

// ---------------------------------------------------------------- arithmetic kernels
//
// Three loops do nearly all the arithmetic: the sums of products behind the
// predictor fit, the prediction error itself, and the fixed predictors' error sums.
// Each is written once, in plain C++, and compiled several times: for any x86
// processor, for SSE4.1 (which adds the 32-bit multiply the second loop needs) and
// for AVX2 (twice the width). Which copy runs is chosen once, from what the
// processor reports. All copies do the same integer arithmetic; only the sums of
// products may differ in their last bits, which can change which predictor is
// tried - never what the stream decodes to.

// (The variants: core/simd/simd.h.)

constexpr unsigned kLags = kMaxLpcOrder + 1;

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-bounds-constant-array-index):
// the callers pass whole blocks, and a checked subscript would cost a branch per sample

// out[lag] = sum over the block of data[i] * data[i - lag]. The compiler may add the
// terms in any order, which is what lets it use vector instructions.
FOC_SIMD_KERNEL void autocorrelate_kernel(const double* FOC_RESTRICT data, std::size_t count,
                                          double* FOC_RESTRICT out) {
#ifdef __clang__
#pragma clang fp reassociate(on)
#endif
  for (std::size_t lag = 0; lag < kLags; ++lag) {
    double sum = 0.0;
    for (std::size_t index = lag; index < count; ++index) {
      sum += data[index] * data[index - lag];
    }
    out[lag] = sum;
  }
}

// The prediction error for a predictor of exactly `Order` taps, in 32-bit arithmetic.
// A fixed tap count lets the compiler unroll the sum and vectorise across samples.
template <unsigned Order>
FOC_SIMD_KERNEL void residual_taps(const std::int32_t* FOC_RESTRICT data, std::size_t count,
                                   const std::int32_t* FOC_RESTRICT coefficients, unsigned shift,
                                   std::int32_t* FOC_RESTRICT out) {
  std::array<std::int32_t, Order> taps{};
  std::copy(coefficients, coefficients + Order, taps.begin());
  for (std::size_t index = Order; index < count; ++index) {
    std::int32_t prediction = 0;
    for (unsigned tap = 0; tap < Order; ++tap) {
      prediction += taps[tap] * data[index - 1 - tap];
    }
    out[index - Order] =
        data[index] - (prediction >> shift);  // NOLINT(bugprone-signed-bitwise): arithmetic shift
  }
}

FOC_SIMD_KERNEL void residual_kernel(const std::int32_t* data, std::size_t count,
                                     const std::int32_t* coefficients, unsigned order, unsigned shift,
                                     std::int32_t* out) {
  switch (order) {  // NOLINT(readability-magic-numbers): one case per tap count
    case 1:
      residual_taps<1>(data, count, coefficients, shift, out);
      break;
    case 2:
      residual_taps<2>(data, count, coefficients, shift, out);
      break;
    case 3:
      residual_taps<3>(data, count, coefficients, shift, out);
      break;
    case 4:
      residual_taps<4>(data, count, coefficients, shift, out);
      break;
    case 5:
      residual_taps<5>(data, count, coefficients, shift, out);
      break;
    case 6:
      residual_taps<6>(data, count, coefficients, shift, out);
      break;
    case 7:
      residual_taps<7>(data, count, coefficients, shift, out);
      break;
    default:
      residual_taps<8>(data, count, coefficients, shift, out);
      break;
  }
}

// totals[k] = sum of |k-th difference| over the block, skipping the first four samples.
FOC_SIMD_KERNEL void fixed_totals_kernel(const std::int32_t* FOC_RESTRICT data, std::size_t count,
                                         std::uint64_t* FOC_RESTRICT totals) {
  std::uint64_t total0 = 0;
  std::uint64_t total1 = 0;
  std::uint64_t total2 = 0;
  std::uint64_t total3 = 0;
  std::uint64_t total4 = 0;
  for (std::size_t index = kMaxFixedOrder; index < count; ++index) {
    const std::int32_t order0 = data[index];
    const std::int32_t order1 = order0 - data[index - 1];
    const std::int32_t order2 = order1 - (data[index - 1] - data[index - 2]);
    const std::int32_t order3 = order2 - (data[index - 1] - (2 * data[index - 2]) + data[index - 3]);
    const std::int32_t order4 =
        order3 - (data[index - 1] - (3 * data[index - 2]) + (3 * data[index - 3]) - data[index - 4]);
    total0 += static_cast<std::uint32_t>(order0 < 0 ? -order0 : order0);
    total1 += static_cast<std::uint32_t>(order1 < 0 ? -order1 : order1);
    total2 += static_cast<std::uint32_t>(order2 < 0 ? -order2 : order2);
    total3 += static_cast<std::uint32_t>(order3 < 0 ? -order3 : order3);
    total4 += static_cast<std::uint32_t>(order4 < 0 ? -order4 : order4);
  }
  totals[0] = total0;
  totals[1] = total1;
  totals[2] = total2;
  totals[3] = total3;
  totals[4] = total4;
}

// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-bounds-constant-array-index)

struct Kernels {
  void (*autocorrelate)(const double*, std::size_t, double*);
  void (*residual)(const std::int32_t*, std::size_t, const std::int32_t*, unsigned, unsigned, std::int32_t*);
  void (*fixed_totals)(const std::int32_t*, std::size_t, std::uint64_t*);
  const char* name;
};

void autocorrelate_baseline(const double* data, std::size_t count, double* out) {
  autocorrelate_kernel(data, count, out);
}
void residual_baseline(const std::int32_t* data, std::size_t count, const std::int32_t* coefficients,
                       unsigned order, unsigned shift, std::int32_t* out) {
  residual_kernel(data, count, coefficients, order, shift, out);
}
void fixed_totals_baseline(const std::int32_t* data, std::size_t count, std::uint64_t* totals) {
  fixed_totals_kernel(data, count, totals);
}
constexpr Kernels kBaseline{.autocorrelate = autocorrelate_baseline,
                            .residual = residual_baseline,
                            .fixed_totals = fixed_totals_baseline,
                            .name = "baseline"};

#if FOC_SIMD_HAVE_VARIANTS
FOC_SIMD_FOR("sse4.1") void autocorrelate_sse41(const double* data, std::size_t count, double* out) {
  autocorrelate_kernel(data, count, out);
}
FOC_SIMD_FOR("sse4.1")
void residual_sse41(const std::int32_t* data, std::size_t count, const std::int32_t* coefficients,
                    unsigned order, unsigned shift, std::int32_t* out) {
  residual_kernel(data, count, coefficients, order, shift, out);
}
FOC_SIMD_FOR("sse4.1")
void fixed_totals_sse41(const std::int32_t* data, std::size_t count, std::uint64_t* totals) {
  fixed_totals_kernel(data, count, totals);
}
constexpr Kernels kSse41{.autocorrelate = autocorrelate_sse41,
                         .residual = residual_sse41,
                         .fixed_totals = fixed_totals_sse41,
                         .name = "sse4.1"};

FOC_SIMD_FOR("avx2") void autocorrelate_avx2(const double* data, std::size_t count, double* out) {
  autocorrelate_kernel(data, count, out);
}
FOC_SIMD_FOR("avx2")
void residual_avx2(const std::int32_t* data, std::size_t count, const std::int32_t* coefficients,
                   unsigned order, unsigned shift, std::int32_t* out) {
  residual_kernel(data, count, coefficients, order, shift, out);
}
FOC_SIMD_FOR("avx2")
void fixed_totals_avx2(const std::int32_t* data, std::size_t count, std::uint64_t* totals) {
  fixed_totals_kernel(data, count, totals);
}
constexpr Kernels kAvx2{.autocorrelate = autocorrelate_avx2,
                        .residual = residual_avx2,
                        .fixed_totals = fixed_totals_avx2,
                        .name = "avx2"};
#endif

// The variants core/simd says to use (FlacEncoder::set_instruction_set pins them, for tests).
const Kernels& kernels() {
#if FOC_SIMD_HAVE_VARIANTS
  switch (simd::in_use()) {
    case simd::InstructionSet::Avx2:
      return kAvx2;
    case simd::InstructionSet::Sse41:
      return kSse41;
    case simd::InstructionSet::Best:
    case simd::InstructionSet::Baseline:
      break;
  }
#endif
  return kBaseline;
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

// `residual` holds block_size - predictor_order values. One pass over them, at the
// finest partitioning; coarser ones are sums of pairs.
RicePlan plan_rice(std::span<const std::int32_t> residual, std::size_t block_size, unsigned predictor_order,
                   unsigned parameter_bits) {
  const unsigned max_parameter = (1U << parameter_bits) - 2;  // the all-ones value is an escape code
  unsigned finest = 0;
  while (finest < kMaxPartitionOrder && block_size % (std::size_t{2} << finest) == 0 &&
         (block_size >> (finest + 1)) > predictor_order) {
    ++finest;
  }
  std::array<std::uint64_t, kMaxPartitions> sums{};
  {
    const std::size_t per_partition = block_size >> finest;
    const std::int32_t* value = residual.data();
    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): the counts add up to residual.size()
    for (std::size_t partition = 0; partition < (std::size_t{1} << finest); ++partition) {
      const std::size_t count = partition == 0 ? per_partition - predictor_order : per_partition;
      std::uint64_t sum = 0;
      for (std::size_t index = 0; index < count; ++index) {
        sum += fold(value[index]);
      }
      value += count;
      sums.at(partition) = sum;
    }
    // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  }

  RicePlan best;
  best.bits = std::numeric_limits<std::uint64_t>::max();
  for (unsigned order = finest + 1; order-- > 0;) {
    const std::size_t partitions = std::size_t{1} << order;
    const std::size_t per_partition = block_size >> order;
    RicePlan plan;
    plan.partition_order = order;
    for (std::size_t partition = 0; partition < partitions; ++partition) {
      const std::size_t count = partition == 0 ? per_partition - predictor_order : per_partition;
      const auto [parameter, bits] = best_parameter(sums.at(partition), count, max_parameter);
      plan.parameters.at(partition) = static_cast<std::uint8_t>(parameter);
      plan.bits += bits + parameter_bits;
    }
    if (plan.bits < best.bits) {
      best = plan;
    }
    for (std::size_t partition = 0; partition < partitions / 2; ++partition) {
      sums.at(partition) = sums.at(partition * 2) + sums.at((partition * 2) + 1);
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

// The classic fixed predictors of order 0..4: which one leaves the smallest error, and
// roughly how many bits that error would take. Every difference of samples of up to
// 25 bits fits 32 bits (16 * 2^24 = 2^28), so plain 32-bit arithmetic is exact.
struct FixedChoice {
  unsigned order = 0;
  std::uint64_t estimated_bits = 0;
};

FixedChoice choose_fixed(std::span<const std::int32_t> samples, unsigned bits_per_sample,
                         const Kernels& kernels) {
  const std::size_t count = samples.size();
  std::array<std::uint64_t, kMaxFixedOrder + 1> totals{};
  kernels.fixed_totals(samples.data(), count, totals.data());
  FixedChoice choice;
  for (unsigned order = 1; order <= kMaxFixedOrder && order < count; ++order) {
    if (totals.at(order) < totals.at(choice.order)) {
      choice.order = order;
    }
  }
  // A Rice code spends about log2(mean magnitude) + 2 bits per value.
  const std::size_t values = count - choice.order;
  const double mean =
      values == 0 ? 0.0 : static_cast<double>(totals.at(choice.order)) / static_cast<double>(values);
  const double per_value = mean > 1.0 ? std::log2(mean) + 2.0 : 2.0;
  choice.estimated_bits = kSubframeHeaderBits + (std::uint64_t{choice.order} * bits_per_sample) +
                          static_cast<std::uint64_t>(per_value * static_cast<double>(values));
  return choice;
}

// The subframe for the fixed predictor of the given order, in full, into `subframe`
// (whose memory is reused).
void fixed_subframe(std::span<const std::int32_t> samples, unsigned order, unsigned bits_per_sample,
                    unsigned parameter_bits, Subframe& subframe) {
  const std::size_t count = samples.size();
  const std::int32_t* FOC_RESTRICT const data = samples.data();
  subframe.kind = Kind::Fixed;
  subframe.order = order;
  subframe.residual.resize(count - order);
  std::int32_t* FOC_RESTRICT const out = subframe.residual.data();
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): indices stay inside `samples`
  switch (order) {
    case 0:
      std::copy(data, data + count, out);
      break;
    case 1:
      for (std::size_t index = 1; index < count; ++index) {
        out[index - 1] = data[index] - data[index - 1];
      }
      break;
    case 2:
      for (std::size_t index = 2; index < count; ++index) {
        out[index - 2] = data[index] - (2 * data[index - 1]) + data[index - 2];
      }
      break;
    case 3:
      for (std::size_t index = 3; index < count; ++index) {
        out[index - 3] = data[index] - (3 * data[index - 1]) + (3 * data[index - 2]) - data[index - 3];
      }
      break;
    default:
      for (std::size_t index = 4; index < count; ++index) {
        // NOLINTNEXTLINE(readability-magic-numbers): binomial weights
        out[index - 4] = data[index] - (4 * data[index - 1]) + (6 * data[index - 2]) - (4 * data[index - 3]) +
                         data[index - 4];
      }
      break;
  }
  // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  subframe.rice = plan_rice(subframe.residual, count, order, parameter_bits);
  subframe.bits = kSubframeHeaderBits + (std::uint64_t{order} * bits_per_sample) + kResidualHeaderBits +
                  subframe.rice.bits;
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
Predictors fit_predictors(std::span<const std::int32_t> samples, std::span<const double> window,
                          const Kernels& kernels, std::vector<double>& windowed) {
  const std::size_t count = samples.size();
  windowed.resize(count);
  std::ranges::transform(samples, window, windowed.begin(), [](std::int32_t sample, double weight) {
    return static_cast<double>(sample) * weight;
  });
  std::array<double, kLags> autocorrelation{};
  kernels.autocorrelate(windowed.data(), count, autocorrelation.data());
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

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): indices stay inside the block

// The same in 64-bit arithmetic. False if a residual does not fit 32 bits.
bool residual_wide(const std::int32_t* data, std::size_t count, Subframe& subframe) {
  const unsigned order = subframe.order;
  const auto shift = static_cast<unsigned>(subframe.shift);
  std::int32_t* const out = subframe.residual.data();
  for (std::size_t index = order; index < count; ++index) {
    std::int64_t prediction = 0;
    for (unsigned tap = 0; tap < order; ++tap) {
      prediction += std::int64_t{subframe.coefficients.at(tap)} * data[index - 1 - tap];
    }
    const std::int64_t residual = data[index] - shift_down(prediction, shift);
    if (!fits_residual(residual)) {
      return false;
    }
    out[index - order] = static_cast<std::int32_t>(residual);
  }
  return true;
}

// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

// Linear prediction fitted to this block, into `subframe` (whose memory is reused).
// Left unusable - never chosen - if the block gives nothing to work with or the
// result cannot be coded.
void lpc_subframe(std::span<const std::int32_t> samples, std::span<const double> window,
                  const Kernels& kernels, unsigned bits_per_sample, unsigned parameter_bits,
                  std::vector<double>& windowed, Subframe& subframe) {
  constexpr std::uint64_t kLpcHeaderBits = 9;  // precision and shift
  subframe.kind = Kind::Lpc;
  subframe.bits = std::numeric_limits<std::uint64_t>::max();
  const std::size_t count = samples.size();
  if (count != window.size() || count <= std::size_t{kMaxLpcOrder} * 2) {
    return;
  }
  const Predictors predictors = fit_predictors(samples, window, kernels, windowed);
  if (predictors.orders == 0) {
    return;
  }
  const unsigned precision = coefficient_precision(bits_per_sample);
  const unsigned order = choose_order(predictors, count, bits_per_sample, precision);
  subframe.order = order;
  if (!quantise(std::span(predictors.coefficients.at(order - 1)).first(order), precision, subframe)) {
    return;
  }
  subframe.residual.resize(count - order);
  // Samples of up to 17 bits and coefficients of 12 keep the whole sum of eight
  // products inside 32 bits (2^16 * 2^11 * 8 = 2^30): the fast path. Anything wider
  // is summed in 64 bits and checked.
  constexpr unsigned kNarrowSampleBits = 17;
  constexpr unsigned kNarrowPrecision = 12;
  if (bits_per_sample <= kNarrowSampleBits && precision <= kNarrowPrecision) {
    kernels.residual(samples.data(), count, subframe.coefficients.data(), order,
                     static_cast<unsigned>(subframe.shift), subframe.residual.data());
  } else if (!residual_wide(samples.data(), count, subframe)) {
    return;
  }
  subframe.rice = plan_rice(subframe.residual, count, order, parameter_bits);
  subframe.bits = kSubframeHeaderBits + (std::uint64_t{order} * bits_per_sample) + kLpcHeaderBits +
                  (std::uint64_t{order} * precision) + kResidualHeaderBits + subframe.rice.bits;
}

// Memory the search below works in, reused from block to block.
struct Scratch {
  std::vector<double> windowed;
  Subframe candidate;
};

// The cheapest way to code one channel of one block, into `best`.
void best_subframe(std::span<const std::int32_t> samples, std::span<const double> window,
                   unsigned bits_per_sample, const Kernels& kernels, Scratch& scratch, Subframe& best) {
  constexpr unsigned kSixteen = 16;
  constexpr unsigned kRiceParameterBits = 4;
  constexpr unsigned kRice2ParameterBits = 5;
  const unsigned parameter_bits = bits_per_sample <= kSixteen ? kRiceParameterBits : kRice2ParameterBits;

  if (std::ranges::all_of(samples,
                          [first = samples.front()](std::int32_t sample) { return sample == first; })) {
    best.kind = Kind::Constant;
    best.bits = kSubframeHeaderBits + bits_per_sample;
    return;
  }
  best.kind = Kind::Verbatim;
  best.bits = kSubframeHeaderBits + (std::uint64_t{bits_per_sample} * samples.size());
  lpc_subframe(samples, window, kernels, bits_per_sample, parameter_bits, scratch.windowed,
               scratch.candidate);
  if (scratch.candidate.bits < best.bits) {
    std::swap(best, scratch.candidate);
  }
  // The fixed predictors rarely beat a fitted one. Their error sums are cheap and say
  // roughly what they would cost; the full work is done only when that is within
  // reach of the best so far.
  constexpr std::uint64_t kMarginDivisor = 16;  // about 6%
  const FixedChoice choice = choose_fixed(samples, bits_per_sample, kernels);
  if (choice.estimated_bits < best.bits + (best.bits / kMarginDivisor)) {
    fixed_subframe(samples, choice.order, bits_per_sample, parameter_bits, scratch.candidate);
    if (scratch.candidate.bits < best.bits) {
      std::swap(best, scratch.candidate);
    }
  }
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
      bits.put_rice(fold(value), parameter);
    }
    position += count;
  }
}

// How many low bits are zero in every one of `samples`: bits the format lets a subframe
// leave out ("wasted bits"). 16-bit sound in a 24-bit stream has eight; so has sound
// turned down by a power of two. None if all samples are zero (a constant says that
// in fewer bits still).
unsigned wasted_bits(std::span<const std::int32_t> samples) noexcept {
  std::uint32_t any = 0;
  for (const std::int32_t sample : samples) {
    any |= static_cast<std::uint32_t>(sample);
  }
  return any == 0 ? 0U : static_cast<unsigned>(std::countr_zero(any));
}

// A channel a block may be encoded as (left, right, mid or side).
struct CandidateChannel {
  std::span<const std::int32_t> samples;
  unsigned bits_per_sample = 0;
  unsigned wasted = 0;  // low bits left out of `samples` (and of `bits_per_sample`)
  // The stream's own channels, for the tally (leave_out_wasted_bits): whether any sample is not
  // zero, and the bits the samples span, the sign's included.
  bool sound = false;
  unsigned width = 0;
};

// The bits a channel's samples use, as two bitmaps: those any of them sets (their low zeros are
// the wasted bits), and those under the sign any of them sets (a negative one's zeros: their
// width is the loudest sample's).
struct BitMap {
  std::uint32_t any = 0;
  std::uint32_t magnitude = 0;
};
BitMap bit_map(std::span<const std::int32_t> samples) noexcept {
  BitMap map;
  for (const std::int32_t sample : samples) {
    const auto bits = static_cast<std::uint32_t>(sample);
    map.any |= bits;
    map.magnitude |= sample < 0 ? ~bits : bits;
  }
  return map;
}

// Low bits that are zero throughout a channel are left out of it: it is encoded as the
// narrower sound it is, from a copy in `narrow` (one a channel). The first `measured` (the
// stream's own) are measured for the tally in the same pass (CandidateChannel::sound, width).
void leave_out_wasted_bits(std::span<CandidateChannel> channels, std::span<std::vector<std::int32_t>> narrow,
                           std::size_t measured) {
  for (std::size_t index = 0; index < channels.size(); ++index) {
    CandidateChannel& channel = channels[index];
    unsigned wasted = 0;
    if (index < measured) {
      const BitMap map = bit_map(channel.samples);
      channel.sound = map.any != 0;
      channel.width = static_cast<unsigned>(std::bit_width(map.magnitude)) + 1U;
      wasted = map.any == 0 ? 0U : static_cast<unsigned>(std::countr_zero(map.any));
    } else {
      wasted = wasted_bits(channel.samples);
    }
    if (wasted == 0 || wasted >= channel.bits_per_sample) {
      continue;
    }
    std::vector<std::int32_t>& without = narrow[index];
    without.resize(channel.samples.size());
    std::ranges::transform(channel.samples, without.begin(), [wasted](std::int32_t sample) {
      return sample >> wasted;  // NOLINT(bugprone-signed-bitwise): an arithmetic shift
    });
    channel.samples = std::span<const std::int32_t>(without);
    channel.bits_per_sample -= wasted;
    channel.wasted = wasted;
  }
}

// `samples` are the subframe's as encoded: without their `wasted` low bits, in
// `bits_per_sample` bits each.
void write_subframe(BitWriter& bits, const Subframe& subframe, std::span<const std::int32_t> samples,
                    unsigned bits_per_sample, unsigned wasted) {
  constexpr unsigned kTypeConstant = 0;
  constexpr unsigned kTypeVerbatim = 1;
  constexpr unsigned kTypeFixed = 8;
  constexpr unsigned kTypeLpc = 32;
  constexpr unsigned kTypeBits = 6;
  // After the type: no wasted bits (0), or 1 and their number, counted out - that many
  // bits, the last of them 1.
  const auto wasted_flag = [&bits, wasted] {
    if (wasted == 0) {
      bits.put(0, 1);
      return;
    }
    bits.put(1, 1);
    bits.put(1, wasted);
  };
  bits.put(0, 1);  // padding
  switch (subframe.kind) {
    case Kind::Constant:
      bits.put(kTypeConstant, kTypeBits);
      wasted_flag();
      bits.put_signed(samples.front(), bits_per_sample);
      return;
    case Kind::Verbatim:
      bits.put(kTypeVerbatim, kTypeBits);
      wasted_flag();
      for (const std::int32_t sample : samples) {
        bits.put_signed(sample, bits_per_sample);
      }
      return;
    case Kind::Fixed:
      bits.put(kTypeFixed | subframe.order, kTypeBits);
      wasted_flag();
      for (const std::int32_t sample : samples.first(subframe.order)) {
        bits.put_signed(sample, bits_per_sample);
      }
      break;
    case Kind::Lpc:
      bits.put(kTypeLpc | (subframe.order - 1), kTypeBits);
      wasted_flag();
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

// The frame's number (fixed block size) or its first sample's (variable), in the UTF-8-like
// variable-length form the format uses: up to 31 bits in 6 bytes, or 36 in 7.
void write_coded_number(BitWriter& bits, std::uint64_t number) {
  constexpr unsigned kContinuationBits = 6;
  constexpr unsigned kContinuationMark = 0x80;
  constexpr unsigned kContinuationMask = 0x3F;
  constexpr std::uint64_t kOneByteLimit = 0x80;
  if (number < kOneByteLimit) {
    bits.put(number, kBitsPerByte);
    return;
  }
  // Number of continuation bytes: 1 for up to 11 bits, then one more per 5 bits, to 6 (36 bits).
  constexpr unsigned kFirstPayload = 11;
  constexpr unsigned kPayloadStep = 5;
  constexpr unsigned kMostExtra = 6;
  unsigned extra = 1;
  while (extra < kMostExtra && (number >> (kFirstPayload + ((extra - 1) * kPayloadStep))) != 0) {
    ++extra;
  }
  const std::uint64_t lead_mark = (0xFF00U >> (extra + 1)) & 0xFFU;  // extra + 1 one-bits, then a zero
  bits.put(lead_mark | (number >> (extra * kContinuationBits)), kBitsPerByte);
  for (unsigned index = extra; index-- > 0;) {
    bits.put(kContinuationMark | ((number >> (index * kContinuationBits)) & kContinuationMask), kBitsPerByte);
  }
}

}  // namespace

// Up to four candidate channels per block: left, right, mid and side.
constexpr std::size_t kMaxCandidates = 4;

struct FlacEncoder::Workspace {
  std::vector<std::vector<std::int32_t>> pending;  // the encoder's pending_ while it is lent
  std::vector<std::int32_t> mid;
  std::vector<std::int32_t> side;
  // A candidate channel without its wasted bits (see wasted_bits()), when it has any.
  std::array<std::vector<std::int32_t>, kMaxCandidates> shifted;
  std::array<Subframe, kMaxCandidates> subframes;
  Scratch scratch;
};

// Workspaces of encoders gone, for the next: one encoder each for a stream's sound, its
// picture's sound and the stream server's, and one more while a skip has two streams.
struct FlacEncoder::Shelf {
  static constexpr std::size_t kKept = 4;
  Mutex mutex;
  std::array<std::unique_ptr<Workspace>, kKept> kept FOC_GUARDED_BY(mutex);
  std::size_t count FOC_GUARDED_BY(mutex) = 0;
};

FlacEncoder::Shelf& FlacEncoder::shelf() {
  // Never destroyed: an encoder may go after the DLL's statics do.
  static Shelf& shelf = *new Shelf;  // NOLINT(cppcoreguidelines-owning-memory)
  return shelf;
}

std::unique_ptr<FlacEncoder::Workspace> FlacEncoder::take_workspace() {
  Shelf& kept = shelf();
  {
    const MutexLock lock(kept.mutex);
    if (kept.count > 0) {
      return std::move(kept.kept.at(--kept.count));
    }
  }
  // A new one has room for a whole block at once: grown as the blocks came, it was made
  // again and again.
  auto workspace = std::make_unique<Workspace>();
  for (std::vector<std::int32_t>* samples :
       {&workspace->mid, &workspace->side, &workspace->scratch.candidate.residual}) {
    samples->reserve(kBlockSize);
  }
  for (std::size_t index = 0; index < kMaxCandidates; ++index) {
    workspace->shifted.at(index).reserve(kBlockSize);
    workspace->subframes.at(index).residual.reserve(kBlockSize);
  }
  workspace->scratch.windowed.reserve(kBlockSize);
  return workspace;
}

void FlacEncoder::keep_workspace(std::unique_ptr<Workspace> workspace) noexcept {
  std::unique_ptr<Workspace> going;  // (a shelf full: freed after the lock)
  Shelf& kept = shelf();
  const MutexLock lock(kept.mutex);
  if (kept.count < Shelf::kKept) {
    kept.kept.at(kept.count++) = std::move(workspace);
  } else {
    going = std::move(workspace);
  }
}

FlacEncoder::~FlacEncoder() {
  if (workspace_ != nullptr) {
    workspace_->pending = std::move(pending_);
    keep_workspace(std::move(workspace_));
  }
}

void FlacEncoder::set_instruction_set(InstructionSet set) noexcept {
  simd::request(set);
}

const char* FlacEncoder::instruction_set_name() noexcept {
  return kernels().name;
}

namespace {

// The adaptive shed's level for a stream's first block: with a test switch (shed_every, step_every),
// off.
std::uint8_t first_level(const FlacEncoder::Format& format) noexcept {
  return (format.variable_blocks && format.shed_every != 0) || format.step_every != 0 ? 0 : format.shed_level;
}

// The test switch's level (Format::step_every) for the block after `frames`: up from 0 to `top`, a
// step every `every` frames, and back down.
std::uint8_t stepped_level(std::uint64_t frames, std::uint32_t every, std::uint8_t top) noexcept {
  const std::uint64_t turn = 2ULL * top;
  const std::uint64_t step = turn == 0 ? 0 : (frames / every) % turn;
  return static_cast<std::uint8_t>(step <= top ? step : turn - step);
}

constexpr std::size_t kMostChannels = 2;  // (Format::channels)

// The low bits zero in every sample of each channel before the shed (a 16-bit source's eight
// in a 24-bit stream), for the tally; `bits_per_sample` for a channel all zero.
using ZeroBits = std::array<unsigned, kMostChannels>;

// The low bits zero before the block was shed, by the shed that shed it (`fixed`: BitShed, else
// the adaptive one; their depth guards' own measure), into `into`; none if neither shed it.
std::span<const unsigned> zero_bits_before(const sound::BitShed& fixed_shed, bool fixed,
                                           const sound::AdaptiveShed& adaptive_shed, bool adaptive,
                                           std::size_t channels, ZeroBits& into) noexcept {
  if (!fixed && !adaptive) {
    return {};
  }
  for (std::size_t channel = 0; channel < channels; ++channel) {
    into.at(channel) = fixed ? fixed_shed.zero_before() : adaptive_shed.zero_before(channel);
  }
  return std::span<const unsigned>(into).first(channels);
}

// A block in the tally: its frames and bytes, the bits each channel kept, and those it had
// before the shed (`before`: none given, the kept ones - nothing was shed).
// A block's noise figure (AdaptiveShed::noise_under), if it has one, counted in the second's
// `counts` (a whole dB each, more in the last) and `blocks`.
void count_noise(std::optional<double> under, std::span<std::uint16_t> counts,
                 std::uint16_t& blocks) noexcept {
  if (!under) {
    return;
  }
  const long step = std::clamp(std::lround(*under), 0L, static_cast<long>(counts.size() - 1));
  ++counts[static_cast<std::size_t>(step)];
  ++blocks;
}

// A block's analysis top in the tally: the adaptive shed's (0 while lossless), its ceiling, and the
// frames in a row the top has been under it.
void tally_top(FlacEncoder::Tally& tally, const sound::AdaptiveShed& shed, std::size_t frames) noexcept {
  tally.top_hz = shed.top_hz();
  tally.ceiling_hz = tally.top_hz == 0 ? 0 : shed.ceiling_hz();
  tally.lowered_frames = tally.top_hz < tally.ceiling_hz ? tally.lowered_frames + frames : 0;
}

// The step the middle one of `count` counted in `counts` is in; Tally::kNoNoise if none were.
std::uint8_t median_step(std::span<const std::uint16_t> counts, std::uint32_t count) noexcept {
  std::uint32_t passed = 0;
  for (std::size_t step = 0; step < counts.size() && count != 0; ++step) {
    passed += counts[step];
    if (2 * passed >= count) {
      return static_cast<std::uint8_t>(step);
    }
  }
  return FlacEncoder::Tally::kNoNoise;
}

void count_block(FlacEncoder::Tally& tally, std::span<const CandidateChannel> channels,
                 std::span<const unsigned> before, unsigned bits_per_sample, std::size_t frames,
                 std::size_t bytes) noexcept {
  tally.frames += frames;
  tally.bytes += bytes;
  tally.block = static_cast<std::uint32_t>(frames);
  for (std::size_t index = 0; index < channels.size(); ++index) {
    const CandidateChannel& channel = channels[index];
    if (!channel.sound) {
      continue;  // (silence tells nothing)
    }
    const unsigned width = std::min(channel.width, bits_per_sample);
    tally.headroom_bit_frames += std::uint64_t{bits_per_sample - width} * frames;
    const unsigned kept = bits_per_sample - channel.wasted;
    // (Rounding with shaped noise can fill a pad the shed kept under: had no fewer than kept.)
    const unsigned had = before.empty() ? kept : std::max(bits_per_sample - before[index], kept);
    tally.kept_bit_frames += std::uint64_t{kept} * frames;
    tally.source_bit_frames += std::uint64_t{had} * frames;
    tally.counted_frames += frames;
  }
}

}  // namespace

FlacEncoder::FlacEncoder(const Format& format)
    : format_(format),
      first_sample_(format.variable_blocks ? format.first_sample : 0),
      level_now_(first_level(format)),
      level_wanted_(level_now_),
      short_now_(short_for(level_now_)),
      workspace_(take_workspace()),
      shed_(format.bits_per_sample, format.shed_level != 0 ? 0 : format.keep_bits),
      adaptive_(format.sample_rate, format.channels, format.bits_per_sample, first_level(format),
                format.shed_tuning) {
  // (The test switch, fixed blocks: the frames numbered from the one its sample falls in.)
  if (!format.variable_blocks) {
    frame_number_ = static_cast<std::uint32_t>(format.first_sample / block_size());
  }
  pending_ = std::move(workspace_->pending);
  pending_.resize(format.channels);
  for (std::vector<std::int32_t>& samples : pending_) {
    samples.clear();
    samples.reserve(kBlockSize);
  }
}

namespace {

// A Tukey window with half its length tapered (the reference encoder's default), for a
// full block of either size: the same for every encoder, made once.
template <std::size_t Size>
std::span<const double> tukey_window_of() {
  static const std::array<double, Size> window = [] {
    constexpr double kTaperedShare = 0.5;
    std::array<double, Size> made{};
    std::ranges::fill(made, 1.0);
    const auto taper = static_cast<std::ptrdiff_t>((kTaperedShare / 2.0) * static_cast<double>(Size)) - 1;
    for (std::ptrdiff_t index = 0; index <= taper; ++index) {
      const double value =
          0.5 - (0.5 * std::cos(std::numbers::pi * static_cast<double>(index) / static_cast<double>(taper)));
      made.at(static_cast<std::size_t>(index)) = value;
      made.at(Size - 1 - static_cast<std::size_t>(index)) = value;
    }
    return made;
  }();
  return window;
}
std::span<const double> tukey_window(std::size_t size) {
  return size == FlacEncoder::kShortBlockSize ? tukey_window_of<FlacEncoder::kShortBlockSize>()
                                              : tukey_window_of<FlacEncoder::kBlockSize>();
}

// The frame header's code for a full block: 256 times a power of two, 8 and up.
unsigned block_size_code(std::size_t size) {
  constexpr unsigned kFor256 = 8;
  constexpr std::size_t k256 = 256;
  return kFor256 + static_cast<unsigned>(std::countr_zero(size / k256));
}

}  // namespace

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
  // The least and most block sizes: one size, or with variable blocks both.
  bits.put(format_.variable_blocks ? kShortBlockSize : block_size(), kBlockSizeBits);
  bits.put(format_.variable_blocks ? kBlockSize : block_size(), kBlockSizeBits);
  bits.put(0, kFrameSizeBits);  // minimum frame size: unknown
  bits.put(0, kFrameSizeBits);  // maximum frame size: unknown
  bits.put(format_.sample_rate, kSampleRateBits);
  bits.put(format_.channels - 1U, kChannelBits);
  bits.put(format_.bits_per_sample - 1U, kSampleSizeBits);
  bits.put(0, kTotalSamplesHighBits);  // total samples: unknown (a live stream)
  bits.put(0, kWordBits);
  for (unsigned word = 0; word < kMd5Words; ++word) {
    bits.put(0, kWordBits);  // MD5 of the audio: not computed
  }
  bits.flush_bytes();
  return out;
}

bool FlacEncoder::short_for(std::uint8_t level) const noexcept {
  return format_.variable_blocks ? level != 0 || format_.keep_bits != 0 : format_.short_blocks;
}

void FlacEncoder::set_shed_level(std::uint8_t level) {
  level_wanted_ = level;
  if (pending_.front().empty()) {
    take_shed_level();
  }
}

void FlacEncoder::retune_shed(std::uint8_t level, sound::AdaptiveShed::Tuning tuning) {
  format_.shed_tuning = tuning;
  adaptive_.retune(tuning);
  if (!format_.short_blocks && !format_.variable_blocks) {
    return;
  }
  format_.shed_level = level;  // (a test switch's turns and steps go to it)
  set_shed_level(level);
}

// Between blocks: the level wanted (and with it the block size) taken.
void FlacEncoder::take_shed_level() {
  if (format_.step_every != 0) {
    level_wanted_ = stepped_level(tally_.frames, format_.step_every, format_.shed_level);
  } else if (format_.variable_blocks && format_.shed_every != 0) {
    level_wanted_ = (first_sample_ / format_.shed_every) % 2 == 1 ? format_.shed_level : 0;
  }
  if (level_wanted_ != level_now_) {
    level_now_ = level_wanted_;
    adaptive_.set_level(level_now_);
    short_now_ = short_for(level_now_);
  }
}

void FlacEncoder::write(std::span<const std::int32_t> interleaved, std::vector<std::byte>& out) {
  const std::size_t channels = format_.channels;
  std::size_t position = 0;
  while (position + channels <= interleaved.size()) {
    for (std::size_t channel = 0; channel < channels; ++channel) {
      pending_.at(channel).push_back(interleaved[position + channel]);
    }
    position += channels;
    if (const std::size_t block = block_size(); pending_.front().size() == block) {
      encode_block(block, out);
    }
  }
}

void FlacEncoder::write_pcm(std::span<const std::byte> pcm, std::vector<std::byte>& out) {
  constexpr unsigned kSixteen = 16;
  constexpr std::uint32_t kSignBit24 = 0x800000;
  constexpr std::int32_t kRange24 = 0x1000000;
  const std::size_t width = format_.bits_per_sample / kBitsPerByte;
  const std::size_t channels = format_.channels;
  const std::size_t frame_bytes = width * channels;
  const std::byte* source = pcm.data();
  std::size_t frames = pcm.size() / frame_bytes;
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): `frames` whole frames lie at `source`
  while (frames > 0) {
    const std::size_t block = block_size();  // (it may change from one block to the next)
    const std::size_t held = pending_.front().size();
    const std::size_t take = std::min(frames, block - held);
    for (std::size_t channel = 0; channel < channels; ++channel) {
      std::vector<std::int32_t>& samples = pending_.at(channel);
      samples.resize(held + take);
      std::int32_t* FOC_RESTRICT const to = samples.data() + held;
      const std::byte* FOC_RESTRICT from = source + (channel * width);
      if (format_.bits_per_sample == kSixteen) {
        for (std::size_t index = 0; index < take; ++index, from += frame_bytes) {
          const unsigned raw =
              std::to_integer<unsigned>(from[0]) | (std::to_integer<unsigned>(from[1]) << kBitsPerByte);
          to[index] = static_cast<std::int16_t>(static_cast<std::uint16_t>(raw));
        }
      } else {
        for (std::size_t index = 0; index < take; ++index, from += frame_bytes) {
          const std::uint32_t raw = std::to_integer<std::uint32_t>(from[0]) |
                                    (std::to_integer<std::uint32_t>(from[1]) << kBitsPerByte) |
                                    (std::to_integer<std::uint32_t>(from[2]) << (2 * kBitsPerByte));
          // Two's complement of 24 bits: the upper half of the range is negative.
          to[index] =
              raw >= kSignBit24 ? static_cast<std::int32_t>(raw) - kRange24 : static_cast<std::int32_t>(raw);
        }
      }
    }
    source += take * frame_bytes;
    frames -= take;
    if (held + take == block) {
      encode_block(block, out);
    }
  }
  // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

void FlacEncoder::finish(std::vector<std::byte>& out) {
  if (!pending_.front().empty()) {
    encode_block(pending_.front().size(), out);
  }
}

void FlacEncoder::encode_block(std::size_t frames, std::vector<std::byte>& out) {
  constexpr unsigned kSync = 0x3FFE;
  constexpr unsigned kSyncBits = 14;
  constexpr unsigned kBlockSize8Bit = 6;
  constexpr unsigned kBlockSize16Bit = 7;
  constexpr std::size_t kEightBitLimit = 256;
  constexpr unsigned kSixteen = 16;
  constexpr unsigned kSampleSize16 = 4;
  constexpr unsigned kSampleSize24 = 6;
  constexpr unsigned kLeftSide = 8;
  constexpr unsigned kSideRight = 9;
  constexpr unsigned kMidSide = 10;
  constexpr std::size_t kFrameSlack = 64;

  const unsigned bits_per_sample = format_.bits_per_sample;
  const std::size_t block = block_size();
  const std::span<const double> window = frames == block ? tukey_window(block) : std::span<const double>{};
  // The sound shed, if told to (Format::keep_bits, Format::shed_level); what it had before, tallied.
  const bool fixed = shed_.apply(pending_, frames);
  const bool adaptive = adaptive_.apply(pending_, frames);
  count_noise(adaptive_.noise_under(), noise_counts_, noise_blocks_);  // (none unless it shed)
  ZeroBits zero_room{};
  const std::span<const unsigned> zero_before =
      zero_bits_before(shed_, fixed, adaptive_, adaptive, format_.channels, zero_room);

  // Candidate channels. For stereo: left, right, mid and side; the frame uses the
  // cheapest pair that still lets the decoder rebuild left and right.
  using Channel = CandidateChannel;
  Workspace& work = *workspace_;
  std::array<Channel, kMaxCandidates> channels{};
  std::size_t candidates = 0;
  for (const std::vector<std::int32_t>& samples : pending_) {
    channels.at(candidates++) = {.samples = std::span(samples).first(frames),
                                 .bits_per_sample = bits_per_sample};
  }
  unsigned assignment = format_.channels - 1U;  // independent channels
  if (format_.channels == 2) {
    work.mid.resize(frames);
    work.side.resize(frames);
    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): all four hold `frames` values
    const std::int32_t* FOC_RESTRICT const left = pending_.at(0).data();
    const std::int32_t* FOC_RESTRICT const right = pending_.at(1).data();
    std::int32_t* FOC_RESTRICT const mid_out = work.mid.data();
    std::int32_t* FOC_RESTRICT const side_out = work.side.data();
    for (std::size_t index = 0; index < frames; ++index) {
      // Samples of at most 24 bits: the sum and the difference fit 32 bits.
      mid_out[index] =
          (left[index] + right[index]) >> 1;  // NOLINT(bugprone-signed-bitwise): arithmetic shift
      side_out[index] = left[index] - right[index];
    }
    // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    channels.at(candidates++) = {.samples = std::span<const std::int32_t>(work.mid),
                                 .bits_per_sample = bits_per_sample};
    channels.at(candidates++) = {.samples = std::span<const std::int32_t>(work.side),
                                 .bits_per_sample = bits_per_sample + 1};
  }
  leave_out_wasted_bits(std::span(channels).first(candidates), work.shifted, format_.channels);
  const Kernels& arithmetic = kernels();
  for (std::size_t index = 0; index < candidates; ++index) {
    best_subframe(channels.at(index).samples, window, channels.at(index).bits_per_sample, arithmetic,
                  work.scratch, work.subframes.at(index));
    work.subframes.at(index).bits += channels.at(index).wasted;  // (counted out in the subframe's header)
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
          work.subframes.at(option.channels.at(0)).bits + work.subframes.at(option.channels.at(1)).bits;
      if (total < smallest) {
        smallest = total;
        assignment = option.assignment;
        chosen = option.channels;
      }
    }
  }

  // The frame is written straight into `out`; its checksums cover what it added.
  const std::size_t start = out.size();
  // Room for the frame, growing the buffer geometrically: an exact reserve() per
  // block would reallocate - and copy everything written so far - every time.
  const std::size_t needed =
      start + (frames * format_.channels * (bits_per_sample / kBitsPerByte)) + kFrameSlack;
  if (out.capacity() < needed) {
    out.reserve(std::max(needed, out.capacity() * 2));
  }
  BitWriter bits(out);
  bits.put(kSync, kSyncBits);
  bits.put(0, 1);                                // reserved
  bits.put(format_.variable_blocks ? 1 : 0, 1);  // the blocking strategy: frames numbered, or their samples
  unsigned block_code = block_size_code(block);
  if (frames != block) {
    block_code = frames <= kEightBitLimit ? kBlockSize8Bit : kBlockSize16Bit;
  }
  bits.put(block_code, 4);
  bits.put(sample_rate_code(format_.sample_rate), 4);
  bits.put(assignment, 4);
  bits.put(bits_per_sample == kSixteen ? kSampleSize16 : kSampleSize24, 3);
  bits.put(0, 1);  // reserved
  write_coded_number(bits, coded_number());
  if (block_code == kBlockSize8Bit) {
    bits.put(frames - 1, kBitsPerByte);
  } else if (block_code == kBlockSize16Bit) {
    bits.put(frames - 1, kSixteen);
  }
  bits.flush_bytes();  // the header is byte-aligned here
  bits.put(crc8(std::span<const std::byte>(out).subspan(start)), kBitsPerByte);

  const std::size_t count = format_.channels == 2 ? 2 : format_.channels;
  for (std::size_t index = 0; index < count; ++index) {
    const std::size_t which = format_.channels == 2 ? chosen.at(index) : index;
    write_subframe(bits, work.subframes.at(which), channels.at(which).samples,
                   channels.at(which).bits_per_sample, channels.at(which).wasted);
  }
  bits.align();
  bits.put(crc16(std::span<const std::byte>(out).subspan(start)), kSixteen);
  bits.flush_bytes();
  count_block(tally_, std::span(channels).first(format_.channels), zero_before, bits_per_sample, frames,
              out.size() - start);
  tally_.level = level_now_;
  tally_top(tally_, adaptive_, frames);
  close_block(frames);
}

// After a block's frame: its frames taken from pending_, and between blocks the shed level wanted.
void FlacEncoder::close_block(std::size_t frames) {
  ++frame_number_;
  first_sample_ += frames;
  if (const std::uint64_t length = tally_.frames - second_began_.frames; length >= format_.sample_rate) {
    constexpr std::uint64_t kBitsPerKilobit = 1000;
    constexpr std::uint64_t kTenths = 10;
    constexpr std::uint32_t kHundred = 100;
    const std::uint64_t counted = tally_.counted_frames - second_began_.counted_frames;
    const auto tenths = [counted](std::uint64_t bit_frames) {
      return counted == 0 ? std::uint16_t{0} : static_cast<std::uint16_t>((bit_frames * kTenths) / counted);
    };
    tally_.seconds.at(tally_.seconds_closed % Tally::kSeconds) = {
        .kbps = static_cast<std::uint32_t>(
            ((tally_.bytes - second_began_.bytes) * std::uint64_t{kBitsPerByte} * format_.sample_rate) /
            (length * kBitsPerKilobit)),
        .kept_tenths = tenths(tally_.kept_bit_frames - second_began_.kept_bit_frames),
        .source_tenths = tenths(tally_.source_bit_frames - second_began_.source_bit_frames),
        .headroom_tenths = tenths(tally_.headroom_bit_frames - second_began_.headroom_bit_frames),
        .top_hundreds = static_cast<std::uint16_t>((tally_.top_hz + (kHundred / 2)) / kHundred),
        .noise_under = median_step(noise_counts_, noise_blocks_),
        .level = tally_.level};
    noise_counts_.fill(0);
    noise_blocks_ = 0;
    ++tally_.seconds_closed;
    second_began_ = {.frames = tally_.frames,
                     .bytes = tally_.bytes,
                     .kept_bit_frames = tally_.kept_bit_frames,
                     .source_bit_frames = tally_.source_bit_frames,
                     .headroom_bit_frames = tally_.headroom_bit_frames,
                     .counted_frames = tally_.counted_frames};
  }
  for (std::vector<std::int32_t>& samples : pending_) {
    samples.erase(samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(frames));
  }
  if (pending_.front().empty()) {
    take_shed_level();
  }
}

}  // namespace foc
