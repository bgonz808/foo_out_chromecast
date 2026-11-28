#include <cstddef>
#include <cstdint>

#include "core/rolling_series.h"
#include "testing.h"

namespace {

using foc::RollingGrid;
using foc::RollingSeries;

// A series keeps the latest values, newest first when asked, and forgets the rest.
FOC_TEST(rolling_series_keeps_the_latest_values) {
  RollingSeries<std::uint32_t, 4> series;
  FOC_CHECK(series.size() == 0 && series.ago(0) == 0 && series.largest() == 0);
  series.push(10);
  series.push(50);
  series.push(30);
  FOC_CHECK(series.size() == 3 && series.pushed() == 3);
  FOC_CHECK(series.ago(0) == 30 && series.ago(1) == 50 && series.ago(2) == 10);
  FOC_CHECK(series.ago(3) == 0);  // nothing that far back yet
  FOC_CHECK(series.largest() == 50);

  series.push(20);
  series.push(5);  // the 10 is now forgotten
  series.push(7);  // and the 50
  FOC_CHECK(series.size() == 4 && series.pushed() == 6);
  FOC_CHECK(series.ago(0) == 7 && series.ago(3) == 30);
  FOC_CHECK(series.ago(4) == 0);
  FOC_CHECK(series.largest() == 30);
}

// A grid collects into one column until it is advanced; finished columns are kept
// like a series, and the largest cell among them sets the shading.
FOC_TEST(rolling_grid_keeps_columns_of_counters) {
  RollingGrid<3, 2> grid;
  grid.add(0, 5);
  grid.add(2, 7);
  grid.add(2, 1);
  FOC_CHECK(grid.columns() == 0 && grid.largest() == 0);
  FOC_CHECK(grid.open().at(0) == 5 && grid.open().at(2) == 8);
  grid.advance();
  FOC_CHECK(grid.columns() == 1);
  FOC_CHECK(grid.ago(0).at(0) == 5 && grid.ago(0).at(1) == 0 && grid.ago(0).at(2) == 8);
  FOC_CHECK(grid.open().at(2) == 0);  // a fresh column
  FOC_CHECK(grid.largest() == 8);

  grid.add(1, 100);
  grid.advance();
  grid.advance();  // an empty column pushes the first one out
  FOC_CHECK(grid.columns() == 2);
  FOC_CHECK(grid.ago(0).at(1) == 0 && grid.ago(1).at(1) == 100);
  FOC_CHECK(grid.ago(2).at(1) == 0);  // not kept
  FOC_CHECK(grid.largest() == 100);
}

// A cell that is full stays full.
FOC_TEST(rolling_grid_cells_do_not_wrap) {
  RollingGrid<1, 1> grid;
  grid.add(0, UINT32_MAX - 1);
  grid.add(0, 5);
  FOC_CHECK(grid.open().at(0) == UINT32_MAX);
}

// Exact figures over the values kept: the smallest, and the value at a percentage of
// the way through them in order.
FOC_TEST(rolling_series_gives_exact_percentiles) {
  RollingSeries<std::uint16_t, 8> series;
  FOC_CHECK(series.smallest() == 0 && series.percentile(50) == 0);
  series.push(40);
  series.push(10);
  series.push(30);
  series.push(20);
  FOC_CHECK(series.smallest() == 10 && series.largest() == 40);
  FOC_CHECK(series.percentile(0) == 10);
  FOC_CHECK(series.percentile(50) == 30);  // the third of four in order
  FOC_CHECK(series.percentile(99) == 40);
  FOC_CHECK(series.percentile(100) == 40);  // never past the last
  // Values that have been forgotten no longer count.
  for (int index = 0; index < 8; ++index) {
    series.push(100);
  }
  FOC_CHECK(series.smallest() == 100 && series.percentile(50) == 100);
}

}  // namespace
