#include "restart_timeline.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace foc::restart_timeline {
namespace {

constexpr double kSecondsPerMinute = 60.0;
constexpr double kMsPerSecond = 1000.0;
constexpr int kMostFields = 3;  // h:m:ss

double seconds_between(std::int64_t from_ms, std::int64_t to_ms) {
  return static_cast<double>(to_ms - from_ms) / kMsPerSecond;
}

double held_seconds(const Times& times) {
  return static_cast<double>(times.sent_ms.value_or(0)) / kMsPerSecond;
}

// foobar2000's own figures, each from its start, and who started playback.
std::string figures_text(const Times& times) {
  const std::string startup = times.startup_s ? std::format("foobar2000's startup {:.2f} s", *times.startup_s)
                                              : std::string("foobar2000's startup not reported");
  const std::string library = times.library_s ? std::format("library ready at {:.2f} s", *times.library_s)
                                              : std::string("library still loading");
  return startup + ", " + library;
}

std::string_view by_text(const Times& times) {
  return times.by_plugin ? "by the plugin" : "by foobar2000";
}

// The cast's moments once describe() has found them all (wall clock, ms). first_load: the
// run's first LOAD, the one that stopped what the device played from before.
struct Cast {
  std::int64_t first_load = 0;
  std::int64_t load = 0;
  std::int64_t playing = 0;
  std::optional<std::int64_t> said;
};

// What the device held, and how it went quiet: cut by the first LOAD, or run out first.
std::string held_text(const Times& times, const Cast& cast, std::uint32_t sent_ms) {
  const std::int64_t ran_out = times.closed_ms + sent_ms;
  const double held = static_cast<double>(sent_ms) / kMsPerSecond;
  if (cast.first_load < ran_out) {
    return std::format("the device held {:.2f} s, cut with {:.2f} s left", held,
                       seconds_between(cast.first_load, ran_out));
  }
  return std::format("the device held {:.2f} s, ran out {:.2f} s before the LOAD", held,
                     seconds_between(ran_out, cast.first_load));
}

// After "LOAD to playing": loaded again before the device played, and when it reported playing.
std::string playing_notes(const Times& times, const Cast& cast) {
  std::string notes;
  if (times.loads == 2) {
    notes = std::format("loaded again {:.2f} s later", seconds_between(cast.first_load, cast.load));
  } else if (times.loads > 2) {
    notes = std::format("loaded {} times, the last {:.2f} s later", times.loads,
                        seconds_between(cast.first_load, cast.load));
  }
  if (cast.said && *cast.said != cast.playing) {
    notes += std::format("{}reported at {:.2f} s", notes.empty() ? "" : "; ",
                         seconds_between(cast.first_load, *cast.said));
  }
  return notes.empty() ? notes : " (" + notes + ")";
}

std::string without_cast(const Times& times) {
  const double reopened = seconds_between(times.closed_ms, times.started_ms);
  std::string line = std::format(
      "restart: foobar2000 reopened {:.2f} s after it was closed, no cast playing within {} s of reopening "
      "- ",
      reopened, times.waited_s);
  if (times.playback_ms) {
    line += std::format("reopened to playback {:.2f} s ({}; {})",
                        seconds_between(times.started_ms, *times.playback_ms), figures_text(times),
                        by_text(times));
  } else {
    line += std::format("no playback ({})", figures_text(times));
  }
  if (times.loads == 0) {
    line += "; no LOAD sent";
  } else if (times.loads == 1) {
    line += "; a LOAD sent, playing never reported";
  } else {
    line += std::format("; {} LOADs sent, playing never reported", times.loads);
  }
  if (times.sent_ms) {
    line += std::format("; the device held {:.2f} s", held_seconds(times));
  }
  return line;
}

}  // namespace

std::optional<double> figure(std::string_view line, std::string_view label) noexcept {
  const std::size_t at = line.find(label);
  if (at == std::string_view::npos) {
    return std::nullopt;
  }
  line.remove_prefix(at + label.size());
  while (!line.empty() && (line.front() == ' ' || line.front() == ':')) {
    line.remove_prefix(1);
  }
  while (!line.empty() && (line.back() == ' ' || line.back() == '\r' || line.back() == '\n')) {
    line.remove_suffix(1);
  }
  double whole = 0.0;  // hours and minutes so far, in minutes
  for (int fields = 1; fields <= kMostFields; ++fields) {
    const std::size_t colon = line.find(':');
    const std::string_view part = line.substr(0, colon);
    const char* const first = std::to_address(part.begin());
    const char* const last = std::to_address(part.end());
    if (colon == std::string_view::npos) {
      double seconds = 0.0;
      const auto [end, error] = std::from_chars(first, last, seconds);
      if (fields == 1 || error != std::errc{} || end != last || part.empty()) {
        return std::nullopt;  // foobar2000 always writes minutes
      }
      return (whole * kSecondsPerMinute) + seconds;
    }
    unsigned number = 0;
    const auto [end, error] = std::from_chars(first, last, number);
    if (error != std::errc{} || end != last || part.empty()) {
      return std::nullopt;
    }
    whole = (whole * kSecondsPerMinute) + static_cast<double>(number);
    line.remove_prefix(colon + 1);
  }
  return std::nullopt;
}

std::string describe(const Times& times) {
  if (!times.load_ms || !times.playing_ms) {
    return without_cast(times);
  }
  const Cast cast{.first_load = times.first_load_ms.value_or(*times.load_ms),
                  .load = *times.load_ms,
                  .playing = *times.playing_ms,
                  .said = times.said_ms};
  std::string line = std::format("restart: playing again {:.2f} s after foobar2000 was closed",
                                 seconds_between(times.closed_ms, cast.playing));
  if (times.sent_ms) {
    const std::int64_t quiet_from = std::min(cast.first_load, times.closed_ms + *times.sent_ms);
    line += std::format(", {:.2f} s silent", seconds_between(quiet_from, cast.playing));
  }
  line +=
      std::format(" - closing and reopening {:.2f} s", seconds_between(times.closed_ms, times.started_ms));
  if (times.playback_ms) {
    line += std::format(", reopened to playback {:.2f} s ({}; {}), playback to LOAD {:.2f} s",
                        seconds_between(times.started_ms, *times.playback_ms), figures_text(times),
                        by_text(times), seconds_between(*times.playback_ms, cast.first_load));
  } else {
    line += std::format(", reopened to LOAD {:.2f} s ({})",
                        seconds_between(times.started_ms, cast.first_load), figures_text(times));
  }
  line += std::format(", LOAD to playing {:.2f} s{}", seconds_between(cast.first_load, cast.playing),
                      playing_notes(times, cast));
  if (times.sent_ms) {
    line += "; " + held_text(times, cast, *times.sent_ms);
  }
  return line;
}

}  // namespace foc::restart_timeline
