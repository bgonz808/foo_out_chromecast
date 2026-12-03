#include "scroll_area.h"

#include <Windows.h>

#include <algorithm>
#include <cstddef>

namespace foc::video {

ScrollArea scroll_area(const RECT& client, const RECT* scroll, const RECT* clip, int dx, int dy) {
  ScrollArea out;
  // What is scrolled, and what of it is touched: both inside the client area.
  RECT source{};
  IntersectRect(&source, scroll != nullptr ? scroll : &client, &client);
  RECT limit{};
  IntersectRect(&limit, clip != nullptr ? clip : &client, &client);
  RECT touched{};
  if (IntersectRect(&touched, &source, &limit) == 0) {
    return out;  // nothing inside the clip: nothing moves, nothing to paint
  }
  RECT landing = source;
  OffsetRect(&landing, dx, dy);
  IntersectRect(&out.moved, &landing, &limit);
  RECT covered{};
  if (IntersectRect(&covered, &touched, &landing) == 0) {
    out.uncovered.at(0) = touched;  // moved clean out of it: all of it again
    out.count = 1;
    return out;
  }
  // The landing area is as large as the source, so it covers `touched` from one side
  // across and from one side down: what is left is a strip at most each way.
  const auto add = [&out](LONG left, LONG top, LONG right, LONG bottom) {
    if (left < right && top < bottom) {
      out.uncovered.at(out.count++) = RECT{.left = left, .top = top, .right = right, .bottom = bottom};
    }
  };
  add(touched.left, touched.top, covered.left, touched.bottom);      // left of it
  add(covered.right, touched.top, touched.right, touched.bottom);    // right of it
  add(covered.left, touched.top, covered.right, covered.top);        // above, between those
  add(covered.left, covered.bottom, covered.right, touched.bottom);  // below
  return out;
}

}  // namespace foc::video
