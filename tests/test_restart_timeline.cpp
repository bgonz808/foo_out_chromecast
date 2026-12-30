// foobar2000 restarted in the middle of a cast (core/timing/restart_timeline.h): its own
// figures read from its Console lines, and the line that tells the restart.
#include <cmath>
#include <optional>
#include <string>

#include "core/timing/restart_timeline.h"
#include "testing.h"

namespace {

using foc::restart_timeline::describe;
using foc::restart_timeline::figure;
using foc::restart_timeline::kLibraryLabel;
using foc::restart_timeline::kStartupLabel;
using foc::restart_timeline::Times;

bool near(std::optional<double> value, double expected) {
  constexpr double kWithin = 1e-9;
  return value.has_value() && std::abs(*value - expected) < kWithin;
}

bool has(const std::string& text, const char* part) {
  return text.find(part) != std::string::npos;
}

FOC_TEST(restart_timeline_reads_foobar2000s_own_figures_as_it_writes_them) {
  // As foobar2000 v2.26 writes them (copied from its Console log).
  FOC_CHECK(near(figure("Startup time : 0:00.185836", kStartupLabel), 0.185836));
  FOC_CHECK(near(figure("Library initialized after 0:00.185962", kLibraryLabel), 0.185962));
  FOC_CHECK(
      near(figure("[2026-12-30 13:17:23.273] Startup time : 0:00.185836\r\n", kStartupLabel), 0.185836));
  FOC_CHECK(near(figure("Startup time : 2:05.5", kStartupLabel), 125.5));
  FOC_CHECK(near(figure("Startup time : 1:02:03.25", kStartupLabel), 3723.25));
}

FOC_TEST(restart_timeline_takes_no_figure_from_other_lines) {
  FOC_CHECK(!figure("User Interface initialized in: 0:00.147895", kStartupLabel).has_value());
  FOC_CHECK(!figure("Startup time : soon", kStartupLabel).has_value());
  FOC_CHECK(!figure("Startup time : 12.5", kStartupLabel).has_value());  // no minutes: not its form
  FOC_CHECK(!figure("Startup time : 0:00.1x", kStartupLabel).has_value());
  FOC_CHECK(!figure("Startup time : 1:2:3:4.5", kStartupLabel).has_value());
  FOC_CHECK(!figure("Startup time : ", kStartupLabel).has_value());
}

// The sandbox restart on the mock receiver with a picture, 2026-12-30: closed, started
// again 1.4 s later, the device cut by the new LOAD while it still held sound.
Times mock_restart() {
  return Times{.closed_ms = 100'000,
               .started_ms = 101'400,
               .startup_s = 0.19,
               .library_s = 0.19,
               .playback_ms = 101'650,
               .by_plugin = true,
               .load_ms = 101'800,
               .first_load_ms = 101'800,
               .loads = 1,
               .playing_ms = 102'800,
               .said_ms = 103'050,
               .sent_ms = 3'300,
               .waited_s = 60};
}

FOC_TEST(restart_timeline_a_load_that_cuts_the_device_short_is_told_with_what_was_left) {
  const std::string line = describe(mock_restart());
  // The steps add up to the whole: 1.40 + 0.25 + 0.15 + 1.00 = 2.80.
  FOC_CHECK(has(line, "restart: playing again 2.80 s after foobar2000 was closed, 1.00 s silent - "));
  FOC_CHECK(has(line, "closing and reopening 1.40 s"));
  FOC_CHECK(has(
      line,
      "reopened to playback 0.25 s (foobar2000's startup 0.19 s, library ready at 0.19 s; by the plugin)"));
  FOC_CHECK(has(line, "playback to LOAD 0.15 s"));
  FOC_CHECK(has(line, "LOAD to playing 1.00 s (reported at 1.25 s)"));
  FOC_CHECK(has(line, "; the device held 3.30 s, cut with 1.50 s left"));
}

FOC_TEST(restart_timeline_a_second_load_is_told_and_the_first_is_counted_from) {
  // As on the mock, 2026-12-30: the resume's seek came after the first LOAD, and a second followed.
  Times times = mock_restart();
  times.first_load_ms = 101'680;
  times.loads = 2;
  const std::string line = describe(times);
  FOC_CHECK(has(line, ", 1.12 s silent - "));
  FOC_CHECK(has(line, "playback to LOAD 0.03 s"));
  FOC_CHECK(has(line, "LOAD to playing 1.12 s (loaded again 0.12 s later; reported at 1.37 s)"));
  FOC_CHECK(has(line, "cut with 1.62 s left"));
  times.said_ms = times.playing_ms;
  times.loads = 3;
  FOC_CHECK(has(describe(times), "LOAD to playing 1.12 s (loaded 3 times, the last 0.12 s later);"));
}

FOC_TEST(restart_timeline_a_device_that_ran_out_first_is_silent_from_then) {
  Times times = mock_restart();
  times.sent_ms = 1'000;  // ran out at 101'000, 0.8 s before the load
  const std::string line = describe(times);
  FOC_CHECK(has(line, ", 1.80 s silent - "));
  FOC_CHECK(has(line, "; the device held 1.00 s, ran out 0.80 s before the LOAD"));
}

FOC_TEST(restart_timeline_says_what_it_does_not_know) {
  Times times = mock_restart();
  times.startup_s.reset();
  times.library_s.reset();
  times.sent_ms.reset();  // a note left by a build that did not keep it
  times.by_plugin = false;
  times.said_ms = times.playing_ms;  // it reported playing at the very start of the stream
  const std::string line = describe(times);
  FOC_CHECK(has(line, "restart: playing again 2.80 s after foobar2000 was closed - closing"));
  FOC_CHECK(has(line, "(foobar2000's startup not reported, library still loading; by foobar2000)"));
  FOC_CHECK(has(line, "LOAD to playing 1.00 s"));
  FOC_CHECK(!has(line, "reported at"));
  FOC_CHECK(!has(line, "held"));
  FOC_CHECK(!has(line, "silent"));
}

FOC_TEST(restart_timeline_without_a_cast_tells_the_start_and_what_became_of_the_load) {
  Times times = mock_restart();
  times.load_ms.reset();
  times.playing_ms.reset();
  times.said_ms.reset();
  times.loads = 0;
  const std::string line = describe(times);
  FOC_CHECK(has(line,
                "restart: foobar2000 reopened 1.40 s after it was closed, no cast playing within 60 s of "
                "reopening - reopened to playback 0.25 s"));
  FOC_CHECK(has(line, "; no LOAD sent; the device held 3.30 s"));
  times.loads = 1;
  FOC_CHECK(has(describe(times), "; a LOAD sent, playing never reported;"));
  times.loads = 2;
  times.playback_ms.reset();
  FOC_CHECK(has(describe(times),
                "- no playback (foobar2000's startup 0.19 s, library ready at 0.19 s); 2 LOADs sent"));
}

}  // namespace
