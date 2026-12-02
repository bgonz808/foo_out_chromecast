// The statistics primitive shared by everything that shows "what has it been like
// lately": a histogram over fixed buckets that forgets old values without storing
// any samples.
//
// It keeps a few generations of counters. rotate() starts a new generation and drops
// the oldest, so counts() and largest() cover between two and three rotation periods
// and stay recent. Memory is fixed: buckets x generations counters, whatever the rate.
//
// `Scale::kEdges` gives the buckets' lower edges: rising, the first one 0. A value
// goes into the last bucket whose edge it reaches, so the final bucket is "this and
// above".
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace foc {

template <typename Scale>
class RollingCounts {
 public:
  static constexpr std::size_t kBuckets = Scale::kEdges.size();
  // How many rotation periods the window spans at most.
  static constexpr std::size_t kGenerations = 3;
  using Counts = std::array<std::uint64_t, kBuckets>;

  // Which bucket a value belongs in: the last one whose edge it reaches.
  [[nodiscard]] static std::size_t bucket_of(std::uint32_t value) noexcept {
    const auto above = std::ranges::upper_bound(Scale::kEdges, value);
    return static_cast<std::size_t>(above - Scale::kEdges.begin()) - 1;
  }

  void record(std::uint32_t value) noexcept {
    const std::size_t bucket = bucket_of(value);
    Generation& current = generations_.front();
    ++current.counts.at(bucket);
    current.largest = std::max(current.largest, value);
    current.smallest = std::min(current.smallest, value);
  }

  // Starts a new generation; the oldest one is forgotten.
  void rotate() noexcept {
    std::ranges::rotate(generations_, generations_.end() - 1);
    generations_.front() = Generation{};
  }

  [[nodiscard]] Counts counts() const noexcept {
    Counts total{};
    for (const Generation& generation : generations_) {
      for (std::size_t index = 0; index < kBuckets; ++index) {
        total.at(index) += generation.counts.at(index);
      }
    }
    return total;
  }

  [[nodiscard]] std::uint64_t samples() const noexcept {
    std::uint64_t total = 0;
    for (const std::uint64_t count : counts()) {
      total += count;
    }
    return total;
  }

  // The largest value recorded in the window (exact, not a bucket edge).
  [[nodiscard]] std::uint32_t largest() const noexcept {
    std::uint32_t result = 0;
    for (const Generation& generation : generations_) {
      result = std::max(result, generation.largest);
    }
    return result;
  }

  // The smallest value recorded in the window (exact); 0 when nothing has been.
  [[nodiscard]] std::uint32_t smallest() const noexcept {
    std::uint32_t result = kNothingYet;
    for (const Generation& generation : generations_) {
      result = std::min(result, generation.smallest);
    }
    return result == kNothingYet ? 0 : result;
  }

  // The lower edge of the bucket below which `fraction` (0..1) of the values in the
  // window fall: 0.5 for the median, 0.99 for all but the worst hundredth. A bucket
  // edge, so as coarse as the scale. 0 when nothing has been recorded.
  [[nodiscard]] std::uint32_t percentile_edge(double fraction) const noexcept {
    const Counts total = counts();
    const std::uint64_t all = samples();
    if (all == 0) {
      return 0;
    }
    const double wanted = std::clamp(fraction, 0.0, 1.0) * static_cast<double>(all);
    std::uint64_t seen = 0;
    for (std::size_t index = 0; index < kBuckets; ++index) {
      seen += total.at(index);
      if (static_cast<double>(seen) >= wanted && total.at(index) != 0) {
        return Scale::kEdges.at(index);
      }
    }
    return Scale::kEdges.back();
  }

 private:
  static constexpr std::uint32_t kNothingYet = std::numeric_limits<std::uint32_t>::max();
  struct Generation {
    Counts counts{};
    std::uint32_t largest = 0;
    std::uint32_t smallest = kNothingYet;
  };
  // Newest first.
  std::array<Generation, kGenerations> generations_{};
};

}  // namespace foc
