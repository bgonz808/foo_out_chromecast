// The Timeline's font (Render > Layout > Font): the family DirectWrite knows a GDI font by,
// foobar2000's fonts' families, the Timeline following foobar2000's font when that is the one
// chosen, and the system's font dialog. The picture's threads only read the family kept with the
// layout (layout_choice.h): foobar2000 is asked on its main thread.
#pragma once

#include <SDK/foobar2000.h>

#include <string>
#include <string_view>

#include "core/video/layout/text_look.h"

namespace foc::layout {

// The family DirectWrite knows `font` by (GDI's "Segoe UI Semibold" is "Segoe UI"); its face name
// if DirectWrite does not know it.
[[nodiscard]] std::wstring family_of(const LOGFONTW& font);
// foobar2000's font of a kind (its user interface's, as last read: layout_colours.h): its family;
// empty before it is read.
[[nodiscard]] std::wstring ui_font_family(video::layout::UiFont which);
// Main thread: where the Timeline's font is foobar2000's, its family as foobar2000 has it now is
// kept (at start-up, and when foobar2000's fonts change): a playing cast takes it in place.
void follow_ui_font();
// Main thread: the system's font dialog over `owner`, starting at `family`: the family picked;
// empty if none was.
[[nodiscard]] std::wstring pick_family(HWND owner, std::wstring_view family);

}  // namespace foc::layout
