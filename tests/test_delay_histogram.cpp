#include <cstdint>

#include "core/delay_histogram.h"
#include "testing.h"

namespace {

using foc::DelayHistogram;

FOC_TEST(delay_histogram_puts_delays_in_the_right_buckets) {
  DelayHistogram histogram;
  histogram.record(0);     // <1
  histogram.record(1);     // 1
  histogram.record(4);     // 3
  histogram.record(5);     // 5
  histogram.record(999);   // 700
  histogram.record(1000);  // 1000
  histogram.record(4999);  // 3000
  histogram.record(5000);  // 5000+
  histogram.record(4000000000U);
  const DelayHistogram::Counts counts = histogram.counts();
  FOC_CHECK(counts.at(0) == 1);
  FOC_CHECK(counts.at(1) == 1);
  FOC_CHECK(counts.at(2) == 0);
  FOC_CHECK(counts.at(3) == 1);
  FOC_CHECK(counts.at(4) == 1);
  FOC_CHECK(counts.at(17) == 1);
  FOC_CHECK(counts.at(18) == 1);
  FOC_CHECK(counts.at(21) == 1);
  FOC_CHECK(counts.at(22) == 2);
  FOC_CHECK(histogram.samples() == 9);
  FOC_CHECK(histogram.worst_ms() == 4000000000U);
  FOC_CHECK(histogram.describe() ==
            "<1ms: 1, 1ms: 1, 3ms: 1, 5ms: 1, 700ms: 1, 1000ms: 1, 3000ms: 1, 5000+ms: 2");
}

FOC_TEST(delay_histogram_forgets_the_oldest_generation) {
  DelayHistogram histogram;
  histogram.record(3600);
  histogram.rotate();
  histogram.record(40);
  histogram.rotate();
  histogram.record(7);
  FOC_CHECK(histogram.worst_ms() == 3600);  // three generations: still inside the window
  FOC_CHECK(histogram.samples() == 3);
  histogram.rotate();
  FOC_CHECK(histogram.worst_ms() == 40);  // the long one has aged out
  FOC_CHECK(histogram.samples() == 2);
  histogram.rotate();
  histogram.rotate();
  FOC_CHECK(histogram.worst_ms() == 0);
  FOC_CHECK(histogram.describe().empty());
}

// The shared rolling window gives percentiles as bucket edges and the largest value
// exactly; both forget old values after three rotations.
FOC_TEST(rolling_counts_give_percentiles_and_the_largest_value) {
  foc::RollingCounts<foc::DelayScale> window;
  FOC_CHECK(window.percentile_edge(0.5) == 0 && window.largest() == 0);  // nothing recorded
  for (int index = 0; index < 98; ++index) {
    window.record(2);
  }
  window.record(250);
  window.record(1234);
  FOC_CHECK(window.samples() == 100);
  FOC_CHECK(window.percentile_edge(0.5) == 2);
  FOC_CHECK(window.percentile_edge(0.99) == 200);  // the 250 ms value's bucket
  FOC_CHECK(window.percentile_edge(1.0) == 1000);  // the 1234 ms value's bucket
  FOC_CHECK(window.largest() == 1234);
  window.rotate();
  window.rotate();
  FOC_CHECK(window.largest() == 1234);
  window.rotate();
  FOC_CHECK(window.largest() == 0 && window.samples() == 0);
}

}  // namespace
