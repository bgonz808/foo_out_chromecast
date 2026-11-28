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

}  // namespace
