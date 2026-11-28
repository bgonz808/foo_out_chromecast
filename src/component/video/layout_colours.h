// What a hosted element is told when it asks its host for colours: the cast
// picture's own, so that it sits in the layout instead of standing out in the
// system's. Used for elements hosted as child windows and for private copies alike.
#pragma once

#include <SDK/foobar2000.h>

namespace foc {

class LayoutColours : public ui_element_instance_callback_receiver {
 public:
  bool query_color(const GUID& what, t_ui_color& out) override {
    constexpr t_ui_color kPanel = RGB(0x16, 0x18, 0x1F);
    constexpr t_ui_color kText = RGB(0xC9, 0xCE, 0xD8);
    constexpr t_ui_color kAccent = RGB(0x4C, 0x8D, 0xF6);
    constexpr t_ui_color kTrack = RGB(0x2A, 0x2E, 0x39);
    if (what == ui_color_background) {
      out = kPanel;
    } else if (what == ui_color_text) {
      out = kText;
    } else if (what == ui_color_highlight) {
      out = kAccent;
    } else if (what == ui_color_selection) {
      out = kTrack;
    } else {
      return false;
    }
    return true;
  }
};

}  // namespace foc
