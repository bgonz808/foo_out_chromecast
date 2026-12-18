// Render > Layout's Spine text: a small dialog of three lines, each a part of the cases' spines as
// title formatting - from its start, in its middle, to its end (core/video/layout/spine.h) - with
// Default, OK and Cancel; in the pages' colors (charts.h), dark where foobar2000 is.
#pragma once

#include <SDK/foobar2000.h>

#include <array>
#include <string>

#include "core/video/layout/spine.h"

namespace foc::pages {

// `scripts` (UTF-8) edited in place; false if cancelled.
[[nodiscard]] bool edit_spine_scripts(HWND owner,
                                      std::array<std::string, video::layout::kSpineParts>& scripts);

}  // namespace foc::pages
