#include <cstddef>
#include <cstdint>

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

}  // namespace
