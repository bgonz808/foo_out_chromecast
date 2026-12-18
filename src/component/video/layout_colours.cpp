#include "layout_colours.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>

#include "component/video/layout/layout_font.h"

namespace foc {
namespace {

std::atomic<COLORREF> g_accent{kLayoutAccentFallback};
std::atomic<void (*)(bool)> g_theme_listener{nullptr};

void tell_theme(bool colours) {
  if (void (*told)(bool) = g_theme_listener.load(); told != nullptr) {
    told(colours);
  }
}

// The kinds of font foobar2000's theme has, and each as last read (the first: the default).
const std::array<GUID, 6> kFontKinds{ui_font_default,   ui_font_tabs,      ui_font_lists,
                                     ui_font_playlists, ui_font_statusbar, ui_font_console};
std::array<std::atomic<HFONT>, kFontKinds.size()> g_fonts{};

// The theme is read once at start-up, so that a cast started before the preview was
// ever opened has the right colour too.
// The SDK's registration macro expands to code this project's lint rules would reject.
// NOLINTBEGIN
// The theme's colors changed: the cast's picture follows, whether or not a preview is
// open (it used to be the preview's tick that looked).
class AccentFollows : public ui_config_callback_impl {
 public:
  void ui_fonts_changed() override {
    refresh_layout_fonts();
    layout::follow_ui_font();
    tell_theme(false);
  }
  void ui_colors_changed() override {
    refresh_layout_accent();
    tell_theme(true);
  }
};

class ReadAccent : public initquit {
 public:
  void on_init() override {
    refresh_layout_accent();
    refresh_layout_fonts();
    layout::follow_ui_font();
    follows_ = std::make_unique<AccentFollows>();
  }
  void on_quit() override { follows_.reset(); }

 private:
  std::unique_ptr<AccentFollows> follows_;
};
initquit_factory_t<ReadAccent> g_read_accent;
// NOLINTEND

}  // namespace

void set_layout_theme_listener(void (*told)(bool colours)) noexcept {
  g_theme_listener.store(told);
}

COLORREF layout_accent() {
  return g_accent.load(std::memory_order_relaxed);
}

HFONT layout_font(const GUID& what) {
  for (std::size_t kind = 0; kind < kFontKinds.size(); ++kind) {
    if (kFontKinds.at(kind) == what) {
      if (HFONT font = g_fonts.at(kind).load(std::memory_order_relaxed); font != nullptr) {
        return font;
      }
      break;
    }
  }
  return g_fonts.front().load(std::memory_order_relaxed);
}

void refresh_layout_fonts() {
  ui_config_manager::ptr manager;
  if (!ui_config_manager::tryGet(manager)) {
    return;
  }
  for (std::size_t kind = 0; kind < kFontKinds.size(); ++kind) {
    g_fonts.at(kind).store(manager->query_font(kFontKinds.at(kind)), std::memory_order_relaxed);
  }
}

void refresh_layout_accent() {
  ui_config_manager::ptr manager;
  t_ui_color highlight = 0;
  if (ui_config_manager::tryGet(manager) && manager->query_color(ui_color_highlight, highlight)) {
    g_accent.store(highlight, std::memory_order_relaxed);
  }
}

}  // namespace foc
