// How long foobar2000 took to come back after closing in the middle of a cast, and how
// long the device was silent: one Console line per such restart (the times and the line:
// core/timing/restart_timeline.h). resume.cpp begins it with the note left at shutdown;
// the first track and the cast's first start fill it in.
#pragma once

#include <cstdint>
#include <optional>

#include "core/timing/start_timeline.h"

namespace foc::restart_report {

// This run follows a shutdown in the middle of a cast: playback stopped at `closed_ms`
// (wall clock), with `sent_ms` sent to the device and not played (none: not noted).
// Main thread; only the first call counts.
void begin(std::int64_t closed_ms, std::optional<std::uint32_t> sent_ms);

// The plugin is about to start playback itself. Main thread.
void starting_playback();

// The first track of this run began. Main thread.
void playback_began();

// A cast start is complete: the device plays (video/start_report.cpp). Any thread.
void cast_playing(const start_timeline::Snapshot& start);

}  // namespace foc::restart_report
