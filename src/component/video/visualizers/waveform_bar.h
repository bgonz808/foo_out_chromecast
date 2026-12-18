// The seek bar's waveform (Layout: Bar style, Waveform): a waveform seekbar's own UI element, hosted
// as the visualizer is (vis_host.h), at the bar's size. The ones known, the first installed taken.
#pragma once

#include <guiddef.h>

#include <optional>

namespace foc::visualizers {

// The Waveform Minibar (mod): foo_wave_minibar_mod.
inline constexpr GUID kWaveformMinibar{
    0x22163E17, 0xCEF9, 0x40FB, {0xA5, 0x46, 0x14, 0x94, 0x73, 0xF6, 0x49, 0xD0}};

// The first known waveform seekbar installed; none: the drawn bar.
[[nodiscard]] std::optional<GUID> installed_waveform_bar();

}  // namespace foc::visualizers
