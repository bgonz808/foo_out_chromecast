#include "layout_colours.h"

#include <atomic>
#include <memory>

namespace foc {
namespace {

std::atomic<COLORREF> g_accent{kLayoutAccentFallback};

// The theme is read once at start-up, so that a cast started before the preview was
// ever opened has the right colour too.
// The SDK's registration macro expands to code this project's lint rules would reject.
// NOLINTBEGIN
// The theme's colors changed: the cast's picture follows, whether or not a preview is
// open (it used to be the preview's tick that looked).
class AccentFollows : public ui_config_callback_impl {
 public:
  void ui_fonts_changed() override {}
  void ui_colors_changed() override { refresh_layout_accent(); }
};

class ReadAccent : public initquit {
 public:
  void on_init() override {
    refresh_layout_accent();
    follows_ = std::make_unique<AccentFollows>();
  }
  void on_quit() override { follows_.reset(); }

 private:
  std::unique_ptr<AccentFollows> follows_;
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
