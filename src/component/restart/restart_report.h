// How long foobar2000 took to come back after closing in the middle of a cast, and how
// long the device was silent: one Console line per such restart (the times and the line:
// core/timing/restart_timeline.h), and a Restart trace event. resume.cpp begins it with the
// note left at shutdown; the first track, the cast's first start and foobar2000's stages
// (startup_stages.h) fill it in. Told once the device plays and the library is ready, or
// when the wait ends without them.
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

// foobar2000's library is ready (startup_stages.cpp). Main thread.
void library_ready();

// The Restart trace event once more, if the restart was told, for a trace that began
// after it. Any thread.
void trace_again() noexcept;

}  // namespace foc::restart_report
