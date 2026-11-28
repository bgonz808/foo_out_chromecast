// A small, bounded record of how long delivery to a device was held up, sampled
// about once a second. Two uses: the worst delay in a rolling window sizes the
// device's buffer, and the bucket counts show what the link is like.
//
// The rolling window itself is RollingCounts (rolling_counts.h); this adds the
// millisecond scale and the wording.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "rolling_counts.h"

namespace foc {

// Bucket lower edges in ms: a 1-2-3-5-7 series (whole milliseconds, so nothing
// between 1 and 2). The first bucket is "under 1 ms", the last "5000 and up". The
// low ones matter on a wired path, the high ones on a poor wireless one.
struct DelayScale {
  static constexpr std::array<std::uint32_t, 23> kEdges{
      0, 1, 2, 3, 5, 7, 10, 15, 20, 30, 50, 70, 100, 150, 200, 300, 500, 700, 1000, 1500, 2000, 3000, 5000};
};

class DelayHistogram {
 public:
  static constexpr const auto& kLowerEdgesMs = DelayScale::kEdges;
  using Counts = RollingCounts<DelayScale>::Counts;
  static constexpr std::size_t kGenerations = RollingCounts<DelayScale>::kGenerations;

  void record(std::uint32_t delay_ms) noexcept { window_.record(delay_ms); }

  // Starts a new generation; the oldest one is forgotten.
  void rotate() noexcept { window_.rotate(); }

  // The longest delay recorded in the window.
  [[nodiscard]] std::uint32_t worst_ms() const noexcept { return window_.largest(); }

  [[nodiscard]] Counts counts() const noexcept { return window_.counts(); }

  [[nodiscard]] std::uint64_t samples() const noexcept { return window_.samples(); }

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
  RollingCounts<DelayScale> window_;
};

}  // namespace foc
