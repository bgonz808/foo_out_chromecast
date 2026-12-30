// foobar2000 restarted in the middle of a cast, in the order it happens: playback stops
// for the shutdown (the device plays on from what it was sent), foobar2000 starts again
// and finishes starting (its own figures, from its Console), playback begins, the cast's
// first stream is loaded and the device plays again. Told as one line per restart;
// component/restart/restart_report.cpp gathers the times.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace foc::restart_timeline {

// One of foobar2000's own figures, in seconds, from a line of its Console: `label`, then
// the time as foobar2000 writes it, [h:]m:ss.fraction ("Startup time : 0:00.185836",
// "Library initialized after 0:00.185962").
[[nodiscard]] std::optional<double> figure(std::string_view line, std::string_view label) noexcept;

inline constexpr std::string_view kStartupLabel = "Startup time";
inline constexpr std::string_view kLibraryLabel = "Library initialized after";

struct Times {
  // Wall clock, ms since 1970.
  std::int64_t closed_ms = 0;       // playback stopped for the shutdown
  std::int64_t started_ms = 0;      // this run of foobar2000 began: its process was created (Windows' figure)
  std::optional<double> startup_s;  // foobar2000's "Startup time"
  std::optional<double> library_s;  // its "Library initialized after"; none yet: still loading
  std::optional<std::int64_t> playback_ms;  // the first track began
  bool by_plugin = false;                   // ... because the plugin started playback
  std::optional<std::int64_t> load_ms;      // the stream the device then played was loaded
  // The first LOAD of this run: it stopped what the device played from before, and the
  // line counts from it. The same as load_ms unless that stream was not the first loaded.
  std::optional<std::int64_t> first_load_ms;
  std::uint32_t loads = 0;  // LOADs sent in this run, by the time the line is told
  // The device played it: when it said so, less how far into the stream it said it was.
  std::optional<std::int64_t> playing_ms;
  std::optional<std::int64_t> said_ms;   // when it said so
  std::optional<std::uint32_t> sent_ms;  // sent to the device and not played, at closing
  int waited_s = 0;                      // how long the cast was waited for
};

[[nodiscard]] std::string describe(const Times& times);

}  // namespace foc::restart_timeline
