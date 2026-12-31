#include "restart_report.h"

#include <SDK/foobar2000.h>

#include <SDK/timer.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "bridge.h"
#include "core/log.h"
#include "core/timing/restart_timeline.h"
#include "core/timing/start_timeline.h"
#include "core/trace.h"
#include "startup_stages.h"

namespace foc::restart_report {
namespace {

// How long after the start a cast is waited for before the restart is told without it.
constexpr int kWaitSeconds = 60;

std::int64_t wall_clock_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::optional<double> seconds(std::optional<std::int32_t> ms) {
  constexpr double kMsPerSecond = 1000.0;
  return ms ? std::optional<double>(static_cast<double>(*ms) / kMsPerSecond) : std::nullopt;
}

// All on the main thread but `g_watching`, which cast_playing() reads first, and the line
// told, which trace_again() reads once `g_told` says it is there (and it changes no more).
std::atomic<bool> g_watching{false};
bool g_begun = false;
restart_timeline::Times g_times;
std::string g_line;
std::atomic<bool> g_told{false};

void tell() {
  if (!g_watching.exchange(false)) {
    return;  // told already
  }
  const startup_stages::Times stages = startup_stages::times();
  g_times.startup_s = seconds(stages.ui_ms);
  g_times.library_s = seconds(stages.library_ms);
  if (!g_times.playing_ms) {
    g_times.loads = start_timeline::snapshot().loads;
  }
  // What the next restart's sound must last for: until the device plays again - or, queued
  // behind what it played, until the new stream was queued (it then played out what it
  // held, however much that was: not a time the restart took).
  if (const std::optional<std::int64_t> back = g_times.queued ? g_times.load_ms : g_times.playing_ms; back) {
    bridge::restart_took(
        static_cast<std::uint32_t>(std::clamp<std::int64_t>(*back - g_times.closed_ms, 0, UINT32_MAX)));
  }
  g_line = restart_timeline::describe(g_times);
  g_told.store(true, std::memory_order_release);
  log(LogLevel::Info, "{}", g_line);
  trace::restart(g_line);
}

}  // namespace

void begin(std::int64_t closed_ms, std::optional<std::uint32_t> sent_ms) {
  if (std::exchange(g_begun, true)) {
    return;
  }
  g_times = restart_timeline::Times{.closed_ms = closed_ms,
                                    .started_ms = startup_stages::times().created_ms,
                                    .startup_s = std::nullopt,
                                    .library_s = std::nullopt,
                                    .playback_ms = std::nullopt,
                                    .by_plugin = false,
                                    .load_ms = std::nullopt,
                                    .first_load_ms = std::nullopt,
                                    .loads = 0,
                                    .queued = false,
                                    .playing_ms = std::nullopt,
                                    .said_ms = std::nullopt,
                                    .sent_ms = sent_ms,
                                    .waited_s = kWaitSeconds};
  g_watching.store(true);
  fb2k::callLater(kWaitSeconds, [] { tell(); });
}

void starting_playback() {
  if (g_watching.load()) {
    g_times.by_plugin = true;
  }
}

void playback_began() {
  if (g_watching.load() && !g_times.playback_ms) {
    g_times.playback_ms = wall_clock_ms();
  }
}

void cast_playing(const start_timeline::Snapshot& start) {
  constexpr auto kPlaying = static_cast<std::size_t>(start_timeline::Stage::Playing);
  const std::int32_t after_load = start.ms.at(kPlaying);
  if (!g_watching.load() || start.stalls != 0 || start.resumed >= 0 || after_load < 0) {
    return;  // not a start, or no restart being watched
  }
  const std::int64_t said = wall_clock_ms();
  // (It said so a little after it began, as far into the stream as it said it was.)
  const std::int64_t playing = said - std::max(start.playing_position_ms, 0);
  const std::int64_t load = said - after_load;
  const std::int64_t first_load = load - std::max(start.first_load_before_ms, 0);
  const std::uint32_t loads = start.loads;
  const bool queued = start.queued;
  fb2k::inMainThread([said, playing, load, first_load, loads, queued] {
    if (!g_watching.load() || g_times.playing_ms) {
      return;
    }
    g_times.said_ms = said;
    g_times.playing_ms = playing;
    g_times.load_ms = load;
    g_times.first_load_ms = first_load;
    g_times.loads = loads;
    g_times.queued = queued;
    if (startup_stages::times().library_ms) {
      tell();
    }  // else told as the library is ready (library_ready()), or as the wait ends
  });
}

void library_ready() {
  if (g_watching.load() && g_times.playing_ms) {
    tell();
  }
}

void trace_again() noexcept {
  if (g_told.load(std::memory_order_acquire)) {
    trace::restart(g_line);
  }
}

}  // namespace foc::restart_report
