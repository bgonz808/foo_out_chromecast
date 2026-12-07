// How long one stage of making the picture takes, picture by picture (or how old a
// picture is at a point on its way, or how far it is from its place in the stream): a
// histogram of the last few minutes (RollingCounts: rotating generations, fixed memory)
// and the most recent values themselves, so that the marks on the histogram's axis
// (min, median, p90, p99, max) are exact rather than bucket edges. Memory is fixed
// whatever the rate.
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

// A picture's age at a point on its way (from the visualizer finishing it): microseconds,
// from a millisecond to seconds - one frame, two, then the fractions of a second a
// fragment of the stream spans.
struct LatencyScale {
  static constexpr std::array<std::uint32_t, 16> kEdges{0,      1000,    2000,    4000,   8000,   16667,
                                                        33333,  50000,   100000,  150000, 250000, 400000,
                                                        600000, 1000000, 1500000, 2500000};
};

// How far the time a picture was drawn for is from its frame's place in the stream:
// signed microseconds, recorded as kZero + the offset (biased(); the histogram's values
// are unsigned) - below kZero the picture shows the sound before its frame's time.
struct SyncScale {
  static constexpr std::uint32_t kZero = 2000000;  // 2 s either way
  static constexpr std::array<std::uint32_t, 16> kEdges{0,
                                                        kZero - 1000000,
                                                        kZero - 500000,
                                                        kZero - 250000,
                                                        kZero - 100000,
                                                        kZero - 50000,
                                                        kZero - 33333,
                                                        kZero - 16667,
                                                        kZero,
                                                        kZero + 16667,
                                                        kZero + 33333,
                                                        kZero + 50000,
                                                        kZero + 100000,
                                                        kZero + 250000,
                                                        kZero + 500000,
                                                        kZero + 1000000};
  [[nodiscard]] static constexpr std::uint32_t biased(std::int64_t micros) noexcept {
    return static_cast<std::uint32_t>(
        std::clamp<std::int64_t>(micros + kZero, 0, static_cast<std::int64_t>(kZero) * 2));
  }
  [[nodiscard]] static constexpr std::int64_t unbiased(std::uint32_t value) noexcept {
    return static_cast<std::int64_t>(value) - kZero;
  }
};

// What is shown of a timing, and all that is: the window's bars, the recent values'
// share of them, the five exact marks, the window's own extremes. A few hundred bytes
// where the timing itself - its last 2048 values, kept to make the marks exact - is
// eight thousand: the timing stays where the values are gathered (the pipeline), and
// this is what is handed on to whoever shows them (the pages' board), only when
// somebody looks. (Until 0.0.72 the board held the timings whole: 146 of its 167 KB,
// copied every second of a cast.)
template <typename Scale>
struct TimingDigestOf {
  using ScaleType = Scale;
  using Counts = RollingCounts<Scale>::Counts;
  // The marks' fractions of the recent values: the smallest, the median, p90, p95, p99, the
  // largest (p95: the Visualizers page's choice of mark).
  static constexpr std::array<double, 6> kFractions{0.0, 0.5, 0.9, 0.95, 0.99, 1.0};

  Counts window{};
  Counts recent{};
  std::array<std::uint32_t, kFractions.size()> marks{};
  std::uint32_t window_smallest = 0;
  std::uint32_t window_largest = 0;
  std::uint32_t values = 0;  // how many recent values the marks are of

  [[nodiscard]] Counts counts() const noexcept { return window; }
  [[nodiscard]] Counts recent_counts() const noexcept { return recent; }
  [[nodiscard]] std::uint32_t smallest() const noexcept { return window_smallest; }
  [[nodiscard]] std::uint32_t largest() const noexcept { return window_largest; }
  [[nodiscard]] std::size_t kept() const noexcept { return values; }
  // One of the marks: the one whose fraction is nearest `fraction` (0, 0.5, 0.9, 0.95,
  // 0.99 and 1 are their own).
  [[nodiscard]] std::uint32_t percentile(double fraction) const noexcept {
    std::size_t nearest = 0;
    for (std::size_t index = 1; index < kFractions.size(); ++index) {
      const double here = kFractions.at(index) > fraction ? kFractions.at(index) - fraction
                                                           : fraction - kFractions.at(index);
      const double best = kFractions.at(nearest) > fraction ? kFractions.at(nearest) - fraction
                                                             : fraction - kFractions.at(nearest);
      if (here < best) {
        nearest = index;
      }
    }
    return marks.at(nearest);
  }
};

template <typename Scale>
class TimingOf {
 public:
  using ScaleType = Scale;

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

  [[nodiscard]] RollingCounts<Scale>::Counts counts() const noexcept { return counts_.counts(); }
  // The largest and the smallest in the histogram's window (exact).
  [[nodiscard]] std::uint32_t largest() const noexcept { return counts_.largest(); }
  [[nodiscard]] std::uint32_t smallest() const noexcept { return counts_.smallest(); }
  // The recent values alone, by the histogram's buckets: what the exact figures below
  // are taken from. A chart that shows the window's bars and the recent values' marks
  // shows two sets of values - a bar with nothing recent in it lies outside "min" to
  // "max", and rightly; this is how a page tells the two apart.
  [[nodiscard]] RollingCounts<Scale>::Counts recent_counts() const noexcept {
    typename RollingCounts<Scale>::Counts counts{};
    for (std::size_t index = 0; index < kept_; ++index) {
      ++counts.at(RollingCounts<Scale>::bucket_of(recent_.at(index)));
    }
    return counts;
  }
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
    const auto rank = static_cast<std::ptrdiff_t>(rank_of(fraction));
    std::nth_element(sorted.begin(), sorted.begin() + rank, end);
    return sorted.at(static_cast<std::size_t>(rank));
  }

  // What is shown of it (TimingDigestOf): the same marks percentile() gives, found with
  // one sort of the recent values in place of five searches of them.
  [[nodiscard]] TimingDigestOf<Scale> digest() const {
    TimingDigestOf<Scale> shown;
    shown.window = counts_.counts();
    shown.recent = recent_counts();
    shown.window_smallest = counts_.smallest();
    shown.window_largest = counts_.largest();
    shown.values = static_cast<std::uint32_t>(kept_);
    if (kept_ != 0) {
      std::array<std::uint32_t, kRecent> sorted = recent_;
      std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(kept_));
      for (std::size_t index = 0; index < shown.marks.size(); ++index) {
        shown.marks.at(index) = sorted.at(rank_of(TimingDigestOf<Scale>::kFractions.at(index)));
      }
    }
    return shown;
  }

 private:
  // Which of the kept values, in rising order, stands at `fraction` of them.
  [[nodiscard]] std::size_t rank_of(double fraction) const noexcept {
    return static_cast<std::size_t>(std::clamp(fraction, 0.0, 1.0) * static_cast<double>(kept_ - 1));
  }

  RollingCounts<Scale> counts_;
  std::array<std::uint32_t, kRecent> recent_{};
  std::size_t next_ = 0;
  std::size_t kept_ = 0;
};

using StageTiming = TimingOf<StageScale>;
using LatencyTiming = TimingOf<LatencyScale>;
using SyncTiming = TimingOf<SyncScale>;
using StageDigest = TimingDigestOf<StageScale>;
using LatencyDigest = TimingDigestOf<LatencyScale>;
using SyncDigest = TimingDigestOf<SyncScale>;

}  // namespace foc::video
