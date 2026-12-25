// Render > Layout's title formatting dialogs, small and in the pages' colors (charts.h), dark where
// foobar2000 is: Spine text - three lines, each a part of the cases' spines (from its start, in its
// middle, to its end: core/video/layout/spine.h) - and Face out if - one line, the Shelf's condition
// (core/video/layout/face_out.h) - each with Default, OK and Cancel.
#pragma once

#include <SDK/foobar2000.h>

#include <array>
#include <string>

#include "core/video/layout/spine.h"

namespace foc::pages {

// `scripts` (UTF-8) edited in place; false if cancelled.
[[nodiscard]] bool edit_spine_scripts(HWND owner,
                                      std::array<std::string, video::layout::kSpineParts>& scripts);
// `script` (UTF-8) edited in place; false if cancelled.
[[nodiscard]] bool edit_face_condition(HWND owner, std::string& script);

}  // namespace foc::pages
