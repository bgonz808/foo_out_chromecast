// The largest value over a span (core/memory/recent_peak.h): what timed elasticity
// decides by - remembered for the span, forgotten after it, in steps of a slot.
#include <chrono>
#include <cstddef>

#include "core/memory/recent_peak.h"
#include "testing.h"

namespace {

using Peak = foc::RecentPeak<10>;
using std::chrono::seconds;

FOC_TEST(recent_peak_remembers_the_most_for_its_span_and_then_forgets) {
  Peak peak(seconds(100));  // slots of 10 s
  const Peak::Clock::time_point start{seconds(1000)};
  FOC_CHECK(peak.peak(start) == 0);
  peak.note(start, 400);
  peak.note(start + seconds(5), 300);  // same slot: the most stays
  FOC_CHECK(peak.peak(start + seconds(5)) == 400);
  peak.note(start + seconds(30), 50);
  FOC_CHECK(peak.peak(start + seconds(90)) == 400);   // within the span
  FOC_CHECK(peak.peak(start + seconds(100)) == 50);   // the first slot out of it
  FOC_CHECK(peak.peak(start + seconds(131)) == 0);    // all of it out
  peak.note(start + seconds(140), 70);
  FOC_CHECK(peak.peak(start + seconds(140)) == 70);
  peak.clear();
  FOC_CHECK(peak.peak(start + seconds(140)) == 0);
}

FOC_TEST(recent_peak_with_no_span_remembers_nothing) {
  Peak peak(Peak::Clock::duration::zero());
  const Peak::Clock::time_point start{seconds(1000)};
  peak.note(start, 400);
  FOC_CHECK(peak.peak(start) == 0);
}

}  // namespace
