#include "restart_report.h"

#include <SDK/foobar2000.h>

#include <SDK/console_manager.h>
#include <SDK/timer.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

#include "core/log.h"
#include "core/timing/restart_timeline.h"
#include "core/timing/start_timeline.h"

namespace foc::restart_report {
namespace {

// How long after the start a cast is waited for before the restart is told without it.
constexpr int kWaitSeconds = 60;

std::int64_t wall_clock_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// When this process was created, by Windows' clock: the start of this run, before
// anything of foobar2000's own (and before its own startup figure begins).
std::int64_t process_created_ms() {
  FILETIME created{};
  FILETIME exited{};
  FILETIME kernel{};
  FILETIME user{};
  if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user) == 0) {
    return wall_clock_ms();
  }
  constexpr std::uint64_t kUnixEpoch = 116'444'736'000'000'000;  // in 100 ns since 1601
  constexpr std::uint64_t kTicksPerMs = 10'000;
  const std::uint64_t ticks = (std::uint64_t{created.dwHighDateTime} << 32U) | created.dwLowDateTime;
  return static_cast<std::int64_t>((ticks - kUnixEpoch) / kTicksPerMs);
}

// foobar2000's own figures from its Console, as it wrote them while starting.
void read_figures(restart_timeline::Times& times) {
  fb2k::console_manager::ptr console;
  if (!fb2k::console_manager::tryGet(console)) {
    return;
  }
  const fb2k::arrayRef lines = console->getLines();
  for (const fb2k::stringRef& line : lines->softTyped<fb2k::string>()) {
    const std::string_view text = line->c_str();
    if (!times.startup_s) {
      times.startup_s = restart_timeline::figure(text, restart_timeline::kStartupLabel);
    }
    if (!times.library_s) {
      times.library_s = restart_timeline::figure(text, restart_timeline::kLibraryLabel);
    }
  }
}

// All on the main thread but `g_watching`, which cast_playing() reads first.
std::atomic<bool> g_watching{false};
bool g_begun = false;
restart_timeline::Times g_times;

void tell() {
  if (!g_watching.exchange(false)) {
    return;  // told already
  }
  read_figures(g_times);
  if (!g_times.playing_ms) {
    g_times.loads = start_timeline::snapshot().loads;
  }
  log(LogLevel::Info, "{}", restart_timeline::describe(g_times));
}

}  // namespace

void begin(std::int64_t closed_ms, std::optional<std::uint32_t> sent_ms) {
  if (std::exchange(g_begun, true)) {
    return;
  }
  g_times = restart_timeline::Times{.closed_ms = closed_ms,
                                    .started_ms = process_created_ms(),
                                    .startup_s = std::nullopt,
                                    .library_s = std::nullopt,
                                    .playback_ms = std::nullopt,
                                    .by_plugin = false,
                                    .load_ms = std::nullopt,
                                    .first_load_ms = std::nullopt,
                                    .loads = 0,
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
  fb2k::inMainThread([said, playing, load, first_load, loads] {
    if (!g_watching.load() || g_times.playing_ms) {
      return;
    }
    g_times.said_ms = said;
    g_times.playing_ms = playing;
    g_times.load_ms = load;
    g_times.first_load_ms = first_load;
    g_times.loads = loads;
    tell();
  });
}

}  // namespace foc::restart_report
