// The bridge over a restart of foobar2000 in the middle of a cast (core/timing/restart_bridge.h):
// asked for from the main menu, it has the playing output send the device more than its
// buffer setting says - this player's own restart time and a guard - and restarts
// foobar2000 once the device holds it (or a wait ends). The output ends its stream in
// order as it goes (output_chromecast.cpp), and the next run picks up (resume.cpp).
#pragma once

#include <cstdint>
#include <memory>

#include "core/net.h"

namespace foc::bridge {

// What the device is to hold, ms; 0: no bridge wanted. Any thread.
[[nodiscard]] std::uint32_t wanted_ms() noexcept;

// The playing output's wake event (none: no output): set as a bridge begins or ends, so the
// output looks at once. Any thread.
void set_wake(std::shared_ptr<const Event> wake);
// That output goes away: `wake` is set no more (if it is still the one). Any thread.
void forget_wake(const std::shared_ptr<const Event>& wake) noexcept;

// From the output while a bridge is wanted: what the device has been sent and not played, ms.
void progress(std::uint32_t held_ms) noexcept;

// A restart of this player was measured (restart_report.cpp): ms from closing to the device
// playing again. Kept for the next bridge's size. Main thread.
void restart_took(std::uint32_t restart_ms);

}  // namespace foc::bridge
