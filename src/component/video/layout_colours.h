// The cast picture's colours. The accent - bars, highlights - is foobar2000's own
// highlight colour, so that the picture matches the user's theme; the rest are the
// picture's dark ground and text.
//
// A hosted element asks its host for colours (LayoutColours), often from a thread
// other than foobar2000's main one, where the theme may not be asked. So the accent
// is read on the main thread (refresh_layout_accent) and kept here.
#pragma once

#include <SDK/foobar2000.h>

#include <cstdint>

namespace foc {

inline constexpr COLORREF kLayoutPanel = RGB(0x16, 0x18, 0x1F);
inline constexpr COLORREF kLayoutText = RGB(0xC9, 0xCE, 0xD8);
inline constexpr COLORREF kLayoutTrack = RGB(0x2A, 0x2E, 0x39);
// Until the theme has been read.
inline constexpr COLORREF kLayoutAccentFallback = RGB(0xE8, 0x6A, 0x3A);

// The accent as last read from the theme (layout_colours.cpp).
[[nodiscard]] COLORREF layout_accent();
// Main thread only: takes the accent from foobar2000's current theme. Done at
// start-up, and by the preview whenever it draws.
void refresh_layout_accent();

// The theme's font of a kind (ui_font_default, ui_font_lists, ...; another kind: the
// default), as last read on the main thread - for an element that asks from any thread.
// foobar2000 owns it. Null before the first read.
[[nodiscard]] HFONT layout_font(const GUID& what);
// Main thread only: reads the theme's fonts. Done at start-up and when they change.
void refresh_layout_fonts();

// A COLORREF (blue in the high byte) as Direct2D's 0xRRGGBB.
[[nodiscard]] constexpr std::uint32_t as_rgb(COLORREF colour) noexcept {
  constexpr unsigned kRedShift = 16;
  constexpr unsigned kGreenShift = 8;
  return (static_cast<std::uint32_t>(GetRValue(colour)) << kRedShift) |
         (static_cast<std::uint32_t>(GetGValue(colour)) << kGreenShift) |
         static_cast<std::uint32_t>(GetBValue(colour));
}

// The cast layout's colour of a kind, as a hosted element is given it - from any thread. The
// layout is dark: asked for dark mode (ui_color_darkmode), it says so (0). False: none of ours.
[[nodiscard]] inline bool layout_color(const GUID& what, t_ui_color& out) {
  if (what == ui_color_background) {
    out = kLayoutPanel;
  } else if (what == ui_color_text) {
    out = kLayoutText;
  } else if (what == ui_color_highlight) {
    out = layout_accent();
  } else if (what == ui_color_selection) {
    out = kLayoutTrack;
  } else if (what == ui_color_darkmode) {
    out = 0;
  } else {
    return false;
  }
  return true;
}

// Told on foobar2000's main thread when the theme's accent (true) or fonts (false) were read
// again: the visualizers' copies hear of it on their own threads (vis_host.cpp). One listener.
void set_layout_theme_listener(void (*told)(bool colours)) noexcept;

class LayoutColours : public ui_element_instance_callback_receiver {
 public:
  // The theme's fonts, as foobar2000's own hosts give them: with none (the SDK's answer),
  // a visualizer draws no text - the built-in Spectrum's frequency and level labels.
  t_ui_font query_font_ex(const GUID& what) override { return layout_font(what); }
  bool query_color(const GUID& what, t_ui_color& out) override { return layout_color(what, out); }
};

}  // namespace foc
