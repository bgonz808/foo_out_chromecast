// A small, bounded record of how long delivery to a device was held up, sampled
// about once a second. Two uses: the worst delay in a rolling window sizes the
// device's buffer, and the bucket counts show what the link is like.
//
// "Rolling" without storing samples: two generations of counters. rotate() drops
// the older one, so worst() and counts() always cover between one and two rotation
// periods.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace foc {

class DelayHistogram {
 public:
  // Bucket lower edges in ms; the first bucket is "under 1 ms", the last "5000 and up".
  static constexpr std::array<std::uint32_t, 13> kLowerEdgesMs{0,   1,   2,   5,    10,   20,  50,
                                                               100, 200, 500, 1000, 2000, 5000};
  using Counts = std::array<std::uint64_t, kLowerEdgesMs.size()>;

  void record(std::uint32_t delay_ms) noexcept {
    const auto above = std::ranges::upper_bound(kLowerEdgesMs, delay_ms);
    const auto bucket = static_cast<std::size_t>(above - kLowerEdgesMs.begin()) - 1;
    ++current_.counts.at(bucket);
    current_.worst_ms = std::max(current_.worst_ms, delay_ms);
  }

  // Starts a new generation; what was recorded two rotations ago is forgotten.
  void rotate() noexcept {
    previous_ = current_;
    current_ = Generation{};
  }

  // The longest delay recorded in the window.
  [[nodiscard]] std::uint32_t worst_ms() const noexcept {
    return std::max(current_.worst_ms, previous_.worst_ms);
  }

  [[nodiscard]] Counts counts() const noexcept {
    Counts total{};
    for (std::size_t index = 0; index < total.size(); ++index) {
      total.at(index) = current_.counts.at(index) + previous_.counts.at(index);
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
  Generation current_;
  Generation previous_;
};

}  // namespace foc
