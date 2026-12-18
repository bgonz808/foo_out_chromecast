#include "waveform_bar.h"

#include <SDK/foobar2000.h>

#include <array>

namespace foc::visualizers {

std::optional<GUID> installed_waveform_bar() {
  constexpr std::array kKnown{kWaveformMinibar};
  for (const GUID& known : kKnown) {
    service_ptr_t<ui_element> element;
    if (ui_element::g_find(element, known)) {
      return known;
    }
  }
  return std::nullopt;
}

}  // namespace foc::visualizers
