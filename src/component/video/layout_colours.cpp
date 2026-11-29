#include "layout_colours.h"

#include <atomic>

namespace foc {
namespace {

std::atomic<COLORREF> g_accent{kLayoutAccentFallback};

// The theme is read once at start-up, so that a cast started before the preview was
// ever opened has the right colour too.
// The SDK's registration macro expands to code this project's lint rules would reject.
// NOLINTBEGIN
class ReadAccent : public initquit {
 public:
  void on_init() override { refresh_layout_accent(); }
  void on_quit() override {}
};
initquit_factory_t<ReadAccent> g_read_accent;
// NOLINTEND

}  // namespace

COLORREF layout_accent() {
  return g_accent.load(std::memory_order_relaxed);
}

void refresh_layout_accent() {
  ui_config_manager::ptr manager;
  t_ui_color highlight = 0;
  if (ui_config_manager::tryGet(manager) && manager->query_color(ui_color_highlight, highlight)) {
    g_accent.store(highlight, std::memory_order_relaxed);
  }
}

}  // namespace foc
