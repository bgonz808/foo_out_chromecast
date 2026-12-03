#include <Windows.h>

#include "core/video/host/scroll_area.h"
#include "testing.h"

namespace {

using foc::video::scroll_area;
using foc::video::ScrollArea;

RECT rect(LONG left, LONG top, LONG right, LONG bottom) {
  return RECT{.left = left, .top = top, .right = right, .bottom = bottom};
}

bool same(const RECT& rect, LONG left, LONG top, LONG right, LONG bottom) {
  return rect.left == left && rect.top == top && rect.right == right && rect.bottom == bottom;
}

// The case found: the Spectrogram's hosted window at 2160p is 3600 wide; it scrolls left
// a column at a time and paints the newest at its own right edge - 3596 to 3600, not at
// 2556 to 2560, where Windows put it (the edge of a 2560-pixel screen).
FOC_TEST(scroll_area_leaves_the_strip_at_the_windows_own_edge) {
  const RECT client = rect(0, 0, 3600, 1280);
  const ScrollArea left = scroll_area(client, nullptr, nullptr, -4, 0);
  FOC_CHECK(left.count == 1 && same(left.uncovered.at(0), 3596, 0, 3600, 1280));
  FOC_CHECK(same(left.moved, 0, 0, 3596, 1280));

  const ScrollArea right = scroll_area(client, nullptr, nullptr, 7, 0);
  FOC_CHECK(right.count == 1 && same(right.uncovered.at(0), 0, 0, 7, 1280));
  const ScrollArea up = scroll_area(client, nullptr, nullptr, 0, -2);
  FOC_CHECK(up.count == 1 && same(up.uncovered.at(0), 0, 1278, 3600, 1280));
}

// Both ways at once: an L - a strip down the side and one along the bottom, not overlapping.
FOC_TEST(scroll_area_both_ways_leaves_an_l) {
  const RECT client = rect(0, 0, 100, 50);
  const ScrollArea both = scroll_area(client, nullptr, nullptr, -10, -5);
  FOC_CHECK(both.count == 2);
  FOC_CHECK(same(both.uncovered.at(0), 90, 0, 100, 50));
  FOC_CHECK(same(both.uncovered.at(1), 0, 45, 90, 50));
  FOC_CHECK(same(both.moved, 0, 0, 90, 45));
}

// Only part scrolled (`scroll`), only part touched (`clip`), all within the window.
FOC_TEST(scroll_area_keeps_to_the_scrolled_and_clipped_part) {
  const RECT client = rect(0, 0, 3600, 1280);
  const RECT part = rect(100, 200, 1100, 700);  // a 1000 x 500 pane
  const ScrollArea pane = scroll_area(client, &part, nullptr, -3, 0);
  FOC_CHECK(pane.count == 1 && same(pane.uncovered.at(0), 1097, 200, 1100, 700));

  const RECT clip = rect(0, 0, 600, 1280);  // only the left of it touched
  const ScrollArea clipped = scroll_area(client, &part, &clip, -3, 0);
  FOC_CHECK(clipped.count == 0);  // what was in the clip is all covered from the right
  // (Pixels may land outside the scrolled part, so long as it is inside the clip.)
  FOC_CHECK(same(clipped.moved, 97, 200, 600, 700));

  const RECT outside = rect(4000, 0, 5000, 100);  // past the window: nothing
  FOC_CHECK(scroll_area(client, &outside, nullptr, -3, 0).count == 0);
  const ScrollArea gone = scroll_area(client, nullptr, nullptr, -5000, 0);  // moved clean out
  FOC_CHECK(gone.count == 1 && same(gone.uncovered.at(0), 0, 0, 3600, 1280));
  FOC_CHECK(scroll_area(client, nullptr, nullptr, 0, 0).count == 0);
}

}  // namespace
