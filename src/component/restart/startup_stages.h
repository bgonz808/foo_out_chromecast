// When foobar2000 reached each stage of its start in this run, by Windows' clock from the
// moment its process was created: components loaded, configuration read, user interface
// up, library ready. foobar2000 tells every component each stage as it reaches it
// (init_stage_callback); the time is taken then, so these are our measurements of its own
// stages, on one clock with the process's creation (and with restart_report's other times).
#pragma once

#include <cstdint>
#include <optional>

namespace foc::startup_stages {

struct Times {
  std::int64_t created_ms = 0;                // wall clock, ms since 1970 (Windows' figure)
  std::optional<std::int32_t> components_ms;  // then, ms after created_ms: components loaded
  std::optional<std::int32_t> config_ms;      // configuration read
  std::optional<std::int32_t> ui_ms;          // user interface up
  // The library loaded (since foobar2000 2.0 in the background, so this stage can come
  // after the user interface and the first track); none: still loading.
  std::optional<std::int32_t> library_ms;
};

// As far as foobar2000 has got. Any thread.
[[nodiscard]] Times times() noexcept;

// The Startup trace event (written as the user interface comes up and as the library is
// ready) once more, for a trace that began after them. Any thread.
void trace_again() noexcept;

}  // namespace foc::startup_stages
