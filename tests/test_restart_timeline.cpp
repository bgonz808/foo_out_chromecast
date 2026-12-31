// foobar2000 restarted in the middle of a cast (core/timing/restart_timeline.h): the line
// that tells the restart.
#include <string>

#include "core/timing/restart_timeline.h"
#include "testing.h"

namespace {

using foc::restart_timeline::describe;
using foc::restart_timeline::Times;

bool has(const std::string& text, const char* part) {
  return text.find(part) != std::string::npos;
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
               .queued = false,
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

FOC_TEST(restart_timeline_a_stream_queued_behind_the_old_one_is_told_without_a_load) {
  // As on the mock, 2026-12-30: the device held 11.27 s, the new stream was queued 0.4 s
  // after the close and played as the old one ended.
  Times times = mock_restart();
  times.queued = true;
  times.sent_ms = 11'270;
  times.load_ms = 100'400;
  times.first_load_ms = 100'400;
  times.started_ms = 100'120;
  times.playback_ms = 100'390;
  times.playing_ms = 111'280;
  times.said_ms = 111'280;
  std::string line = describe(times);
  FOC_CHECK(
      has(line, "restart: playing the new stream 11.28 s after foobar2000 was closed, 0.01 s silent - "));
  FOC_CHECK(has(line, "playback to queued 0.01 s, queued to playing 10.88 s; the device held 11.27 s"));
  FOC_CHECK(!has(line, "LOAD"));
  FOC_CHECK(!has(line, "moved on"));
  // The device moved on before all it was thought to hold had played.
  times.playing_ms = 110'400;
  line = describe(times);
  FOC_CHECK(has(line, ", 0.00 s silent - "));
  FOC_CHECK(has(line, "the device held 11.27 s, moved on with 0.87 s left"));
}

}  // namespace
