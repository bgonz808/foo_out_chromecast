// How long one stage of making the picture takes, picture by picture: a histogram of
// the last few minutes (RollingCounts: rotating generations, fixed memory) and the most
// recent values themselves, so that the marks on the histogram's axis (min, median,
// p90, p99, max) are exact rather than bucket edges. Memory is fixed whatever the rate.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "core/rolling_counts.h"

namespace foc::video {

// Microseconds: fine below a millisecond (where the graphics card's steps are), then
// up to one frame at 60 a second (16.7 ms) and two (33.3 ms) - the last bucket is
// "two frames or more".
struct StageScale {
  static constexpr std::array<std::uint32_t, 16> kEdges{0,    50,   100,  250,  500,  750,   1000,  1500,
                                                        2000, 3000, 4000, 6000, 8000, 12000, 16667, 33333};
};

class StageTiming {
 public:
  // The most recent values kept exactly: about half a minute at 60 a second.
  static constexpr std::size_t kRecent = 2048;

  void record(std::uint32_t micros) noexcept {
    counts_.record(micros);
    recent_.at(next_) = micros;
    next_ = (next_ + 1) % kRecent;
    kept_ = std::min(kept_ + 1, kRecent);
  }
  // Starts a new generation of the histogram (the recent values are not affected).
  void rotate() noexcept { counts_.rotate(); }

  [[nodiscard]] RollingCounts<StageScale>::Counts counts() const noexcept { return counts_.counts(); }
  // The largest in the histogram's window (exact).
  [[nodiscard]] std::uint32_t largest() const noexcept { return counts_.largest(); }
  // How many recent values the exact figures below are taken from.
  [[nodiscard]] std::size_t kept() const noexcept { return kept_; }

  // Exact, over the recent values: 0 the smallest, 0.5 the median, 1 the largest. 0 when
  // nothing has been recorded.
  [[nodiscard]] std::uint32_t percentile(double fraction) const {
    if (kept_ == 0) {
      return 0;
    }
    std::array<std::uint32_t, kRecent> sorted = recent_;
    const auto end = sorted.begin() + static_cast<std::ptrdiff_t>(kept_);
    const auto rank =
        static_cast<std::ptrdiff_t>(std::clamp(fraction, 0.0, 1.0) * static_cast<double>(kept_ - 1));
    std::nth_element(sorted.begin(), sorted.begin() + rank, end);
    return sorted.at(static_cast<std::size_t>(rank));
  }

 private:
  RollingCounts<StageScale> counts_;
  std::array<std::uint32_t, kRecent> recent_{};
  std::size_t next_ = 0;
  std::size_t kept_ = 0;
};

}  // namespace foc::video
