// A small, bounded record of how long delivery to a device was held up, sampled
// about once a second. Two uses: the worst delay in a rolling window sizes the
// device's buffer, and the bucket counts show what the link is like.
//
// "Rolling" without storing samples: a few generations of counters. rotate() starts
// a new one and drops the oldest, so worst() and counts() cover between two and
// three rotation periods and stay recent.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace foc {

class DelayHistogram {
 public:
  // Bucket lower edges in ms: a 1-2-3-5-7 series (whole milliseconds, so nothing
  // between 1 and 2). The first bucket is "under 1 ms", the last "5000 and up". The
  // low ones matter on a wired path, the high ones on a poor wireless one.
  static constexpr std::array<std::uint32_t, 23> kLowerEdgesMs{
      0, 1, 2, 3, 5, 7, 10, 15, 20, 30, 50, 70, 100, 150, 200, 300, 500, 700, 1000, 1500, 2000, 3000, 5000};
  using Counts = std::array<std::uint64_t, kLowerEdgesMs.size()>;
  // How many rotation periods the window spans at most.
  static constexpr std::size_t kGenerations = 3;

  void record(std::uint32_t delay_ms) noexcept {
    const auto above = std::ranges::upper_bound(kLowerEdgesMs, delay_ms);
    const auto bucket = static_cast<std::size_t>(above - kLowerEdgesMs.begin()) - 1;
    Generation& current = generations_.front();
    ++current.counts.at(bucket);
    current.worst_ms = std::max(current.worst_ms, delay_ms);
  }

  // Starts a new generation; the oldest one is forgotten.
  void rotate() noexcept {
    std::ranges::rotate(generations_, generations_.end() - 1);
    generations_.front() = Generation{};
  }

  // The longest delay recorded in the window.
  [[nodiscard]] std::uint32_t worst_ms() const noexcept {
    std::uint32_t worst = 0;
    for (const Generation& generation : generations_) {
      worst = std::max(worst, generation.worst_ms);
    }
    return worst;
  }

  [[nodiscard]] Counts counts() const noexcept {
    Counts total{};
    for (const Generation& generation : generations_) {
      for (std::size_t index = 0; index < total.size(); ++index) {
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

  // The non-empty buckets, e.g. "<1ms: 12, 2ms: 340, 200ms: 3".
  [[nodiscard]] std::string describe() const {
    std::string text;
    const Counts total = counts();
    for (std::size_t index = 0; index < total.size(); ++index) {
      if (total.at(index) == 0) {
        continue;
      }
      if (!text.empty()) {
        text += ", ";
      }
      if (index == 0) {
        text += "<1ms";
      } else {
        text += std::to_string(kLowerEdgesMs.at(index)) + (index + 1 == total.size() ? "+ms" : "ms");
      }
      text += ": " + std::to_string(total.at(index));
    }
    return text;
  }

 private:
  struct Generation {
    Counts counts{};
    std::uint32_t worst_ms = 0;
  };
  // Newest first.
  std::array<Generation, kGenerations> generations_{};
};

}  // namespace foc
