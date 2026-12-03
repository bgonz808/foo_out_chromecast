// Where a window's scroll leaves nothing: the part of the scrolled area that no moved
// pixels land on, which the window paints again (a scrolling spectrogram: the newest
// column, at the window's edge).
//
// Windows works this out for what can be seen on this screen; a hosted visualizer's
// window is wider than the screen at 2160p (3600 pixels on a 2560-pixel laptop screen),
// so Windows puts the strip at the screen's edge and the window's own edge is never
// painted (measured: the picture ended at x = 2560). Worked out here for the whole
// window instead, as ScrollWindowEx describes it: `scroll` (null: the client area) moves
// by (dx, dy); only what lies inside `clip` (null: the client area) is touched.
#pragma once

#include <Windows.h>

#include <array>
#include <cstddef>

namespace foc::video {

struct ScrollArea {
  RECT moved{};                     // where the moved pixels land (empty: none do)
  std::array<RECT, 2> uncovered{};  // what is to be painted again: none, one strip, or an L
  std::size_t count = 0;            // of uncovered
};

[[nodiscard]] ScrollArea scroll_area(const RECT& client, const RECT* scroll, const RECT* clip, int dx,
                                     int dy);

}  // namespace foc::video
