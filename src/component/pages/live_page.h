// A preferences page that shows live figures: one window that paints everything
// itself (see charts.h) once a second, and scrolls when what it shows is taller than
// the space the preferences dialog gives it. The page only exists while it is open.
#pragma once

#include <SDK/foobar2000.h>

namespace foc {

// Paints a page's content into `dc`. `area` is the visible width and height, with its
// top moved up by how far the page is scrolled: drawing starts at area.top as usual,
// and what falls outside the window is simply not seen. Returns how tall the content
// is, in pixels, from area.top.
using DrawPage = int (*)(HDC dc, const RECT& area);

class LivePageInstance : public preferences_page_instance {
 public:
  LivePageInstance(HWND parent, DrawPage draw);
  ~LivePageInstance();
  LivePageInstance(const LivePageInstance&) = delete;
  LivePageInstance& operator=(const LivePageInstance&) = delete;
  LivePageInstance(LivePageInstance&&) = delete;
  LivePageInstance& operator=(LivePageInstance&&) = delete;

  // Nothing to apply or reset: the page only shows.
  t_uint32 get_state() override { return preferences_state::dark_mode_supported; }
  fb2k::hwnd_t get_wnd() override { return window_; }
  void apply() override {}
  void reset() override {}

 private:
  HWND window_ = nullptr;
};

}  // namespace foc
