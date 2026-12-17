#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "core/rolling_counts.h"
#include "core/video/stats/stage_timing.h"
#include "testing.h"

namespace {

using foc::video::StageScale;
using foc::video::StageTiming;

// The marks are exact values, not bucket edges.
FOC_TEST(stage_timing_marks_are_exact) {
  StageTiming timing;
  FOC_CHECK(timing.percentile(0.5) == 0 && timing.kept() == 0);
  constexpr std::uint32_t kValues = 101;
  for (std::uint32_t value = 0; value < kValues; ++value) {
    timing.record(1000 + (value * 7));  // 1000, 1007, ... 1700 us: all in one or two buckets
  }
  FOC_CHECK(timing.kept() == kValues);
  FOC_CHECK(timing.percentile(0.0) == 1000);
  FOC_CHECK(timing.percentile(0.5) == 1350);
  FOC_CHECK(timing.percentile(0.9) == 1630);
  FOC_CHECK(timing.percentile(1.0) == 1700);
  FOC_CHECK(timing.largest() == 1700);
}

// Only the most recent values make the marks; the histogram keeps counting.
FOC_TEST(stage_timing_keeps_the_most_recent_values) {
  StageTiming timing;
  for (std::size_t index = 0; index < StageTiming::kRecent; ++index) {
    timing.record(30000);  // a slow spell...
  }
  for (std::size_t index = 0; index < StageTiming::kRecent; ++index) {
    timing.record(400);  // ...long gone from the recent values
  }
  FOC_CHECK(timing.kept() == StageTiming::kRecent);
  FOC_CHECK(timing.percentile(1.0) == 400);
  std::uint64_t counted = 0;
  for (const std::uint64_t count : timing.counts()) {
    counted += count;
  }
  FOC_CHECK(counted == std::uint64_t{2} * StageTiming::kRecent);
  FOC_CHECK(timing.largest() == 30000);  // the histogram's window still has it
  // One frame at 60 a second, and two, are edges of their own.
  FOC_CHECK(StageScale::kEdges.at(StageScale::kEdges.size() - 2) == 16667);
}

// The chart shows the window's bars and the recent values' marks: two sets of values.
// Seen on the page as a mistake (2026-12-01: "the max is sometimes incorrectly associated,
// note the bars" - bars at 4 to 8 ms, "max 0.75"). What tells them apart must hold: the
// recent values' own counts, whose first and last occupied buckets are where min and max
// are; and the window's own smallest and largest for what lies outside those.
FOC_TEST(stage_timing_says_which_bars_its_marks_speak_for) {
  StageTiming timing;
  const auto none = timing.recent_counts();
  FOC_CHECK(std::ranges::all_of(none, [](std::uint64_t count) { return count == 0; }));
  FOC_CHECK(timing.smallest() == 0 && timing.largest() == 0);

  // A few outliers long ago - two slow ones, one fast one - then steady values.
  timing.record(5000);
  timing.record(7000);
  timing.record(20);
  for (std::size_t index = 0; index < StageTiming::kRecent; ++index) {
    timing.record(60 + static_cast<std::uint32_t>(index % 700));  // 60 .. 759 us
  }
  const auto window = timing.counts();
  const auto recent = timing.recent_counts();
  std::uint64_t in_recent = 0;
  for (std::size_t bucket = 0; bucket < recent.size(); ++bucket) {
    in_recent += recent.at(bucket);
    FOC_CHECK(recent.at(bucket) <= window.at(bucket));  // (nothing was forgotten yet)
  }
  FOC_CHECK(in_recent == timing.kept() && timing.kept() == StageTiming::kRecent);
  // min and max lie in the first and the last bucket that has recent values...
  const auto occupied = [&recent](std::size_t bucket) { return recent.at(bucket) != 0; };
  std::size_t first = 0;
  while (!occupied(first)) {
    ++first;
  }
  std::size_t last = recent.size() - 1;
  while (!occupied(last)) {
    --last;
  }
  using Buckets = foc::RollingCounts<StageScale>;
  FOC_CHECK(Buckets::bucket_of(timing.percentile(0.0)) == first);
  FOC_CHECK(Buckets::bucket_of(timing.percentile(1.0)) == last);
  FOC_CHECK(timing.percentile(0.0) == 60 && timing.percentile(1.0) == 759);
  // ...every mark between them lies in a bucket that has recent values...
  for (const double fraction : {0.5, 0.9, 0.99}) {
    FOC_CHECK(occupied(Buckets::bucket_of(timing.percentile(fraction))));
  }
  // ...and the bars outside them are the window's alone, answered by its own extremes.
  FOC_CHECK(window.at(Buckets::bucket_of(5000)) == 1 && recent.at(Buckets::bucket_of(5000)) == 0);
  FOC_CHECK(window.at(Buckets::bucket_of(7000)) == 1 && recent.at(Buckets::bucket_of(7000)) == 0);
  FOC_CHECK(window.at(0) == 1 && recent.at(0) == 0);
  FOC_CHECK(timing.largest() == 7000 && timing.smallest() == 20);
  FOC_CHECK(Buckets::bucket_of(timing.largest()) > last && Buckets::bucket_of(timing.smallest()) < first);

  // Once the window has forgotten the outliers its extremes are the recent ones' again
  // (a window forgets by generations: after as many rotations as it has).
  for (std::size_t generation = 0; generation < Buckets::kGenerations; ++generation) {
    timing.rotate();
  }
  FOC_CHECK(timing.largest() == 0 && timing.smallest() == 0);  // nothing in the window now
  timing.record(300);
  FOC_CHECK(timing.largest() == 300 && timing.smallest() == 300);
  // The recent values are still all there: more of them in a bucket than the window
  // has. (The page draws a bar as tall as the larger of the two.)
  const auto after = timing.recent_counts();
  FOC_CHECK(after.at(Buckets::bucket_of(300)) > timing.counts().at(Buckets::bucket_of(300)));
}

// Fewer values than are kept: the recent counts are the window's, bucket for bucket.
FOC_TEST(stage_timing_recent_counts_are_the_histogram_s_while_everything_is_recent) {
  StageTiming timing;
  constexpr std::uint32_t kValues = 500;
  for (std::uint32_t value = 0; value < kValues; ++value) {
    timing.record(value * 37);  // 0 .. 18463 us: most buckets
  }
  FOC_CHECK(timing.recent_counts() == timing.counts());
  FOC_CHECK(timing.smallest() == timing.percentile(0.0) && timing.largest() == timing.percentile(1.0));
}

// What is handed to the pages is a digest (0.0.73), not the 2048 values: it must say
// exactly what the timing says - the same five marks, the same bars, the same extremes -
// and be small, or the point of it is lost.
FOC_TEST(stage_timing_digest_says_what_the_timing_says_in_a_few_hundred_bytes) {
  using foc::video::StageDigest;
  constexpr std::size_t kSmall = 400;
  FOC_CHECK(sizeof(StageDigest) <= kSmall);
  FOC_CHECK(sizeof(StageTiming) > 20 * sizeof(StageDigest));  // (what a board of digests saves)

  const StageTiming none;
  const StageDigest nothing = none.digest();
  FOC_CHECK(nothing.kept() == 0 && nothing.percentile(0.5) == 0 && nothing.largest() == 0);

  // Values in no order, with outliers long gone from the recent ones and some within.
  StageTiming timing;
  timing.record(9000);
  timing.record(15);
  std::uint32_t state = 12345;
  for (std::size_t index = 0; index < StageTiming::kRecent + 500; ++index) {
    constexpr std::uint32_t kMultiplier = 1103515245;
    constexpr std::uint32_t kIncrement = 12345;
    constexpr std::uint32_t kShift = 8;
    state = (state * kMultiplier) + kIncrement;
    timing.record(40 + ((state >> kShift) % 3000));  // 40 .. 3039 us
  }
  const StageDigest shown = timing.digest();
  FOC_CHECK(shown.kept() == timing.kept());
  FOC_CHECK(shown.counts() == timing.counts());
  FOC_CHECK(shown.recent_counts() == timing.recent_counts());
  FOC_CHECK(shown.smallest() == timing.smallest() && shown.largest() == timing.largest());
  FOC_CHECK(shown.smallest() == 15 && shown.largest() == 9000);
  for (const double fraction : StageDigest::kFractions) {
    FOC_CHECK(shown.percentile(fraction) == timing.percentile(fraction));
  }
  // The marks rise, and a fraction between two of them is given the nearer one.
  for (std::size_t index = 1; index < shown.marks.size(); ++index) {
    FOC_CHECK(shown.marks.at(index) >= shown.marks.at(index - 1));
  }
  FOC_CHECK(shown.percentile(0.52) == shown.percentile(0.5));
  FOC_CHECK(shown.percentile(0.98) == shown.percentile(0.99));
  FOC_CHECK(shown.percentile(0.94) == shown.percentile(0.95));  // (p95: a mark of its own)
  FOC_CHECK(shown.percentile(-1.0) == shown.percentile(0.0) &&
            shown.percentile(7.0) == shown.percentile(1.0));

  // A single value: every mark is it.
  StageTiming one;
  one.record(777);
  const StageDigest single = one.digest();
  for (const double fraction : StageDigest::kFractions) {
    FOC_CHECK(single.percentile(fraction) == 777);
  }
  FOC_CHECK(single.kept() == 1);
}

}  // namespace
