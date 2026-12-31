#include "startup_stages.h"

#include <SDK/foobar2000.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>

#include "core/trace.h"
#include "restart_report.h"

namespace foc::startup_stages {
namespace {

std::int64_t wall_clock_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// When this process was created, by Windows' clock: the start of this run, before
// anything of foobar2000's own.
std::int64_t read_created_ms() {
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

std::int64_t created_ms() {
  static const std::int64_t created = read_created_ms();
  return created;
}

// ms after created_ms(); kNotYet: not reached. Written on the main thread, read anywhere.
constexpr std::int32_t kNotYet = -1;
std::atomic<std::int32_t> g_components{kNotYet};
std::atomic<std::int32_t> g_config{kNotYet};
std::atomic<std::int32_t> g_ui{kNotYet};
std::atomic<std::int32_t> g_library{kNotYet};

std::optional<std::int32_t> reached(const std::atomic<std::int32_t>& stage) {
  const std::int32_t ms = stage.load();
  return ms == kNotYet ? std::nullopt : std::optional<std::int32_t>(ms);
}

void trace_now() noexcept {
  trace::startup({.components_ms = g_components.load(),
                  .config_ms = g_config.load(),
                  .ui_ms = g_ui.load(),
                  .library_ms = g_library.load()});
}

std::int32_t ms_now() {
  constexpr std::int64_t kMost = std::numeric_limits<std::int32_t>::max();
  const std::int64_t after = wall_clock_ms() - created_ms();
  return static_cast<std::int32_t>(std::clamp<std::int64_t>(after, 0, kMost));
}

class StageClock : public init_stage_callback {
 public:
  void on_init_stage(t_uint32 stage) override {
    const std::int32_t ms = ms_now();
    if (stage == init_stages::before_config_read) {
      g_components.store(ms);
    } else if (stage == init_stages::after_config_read) {
      g_config.store(ms);
    } else if (stage == init_stages::after_ui_init) {
      g_ui.store(ms);
      trace_now();
    } else if (stage == init_stages::after_library_init) {
      // (Since foobar2000 2.0 out of order, once the library has loaded in the background;
      // the library's own library_callback_v2::on_library_initialized came within 1 ms of
      // it, measured.)
      g_library.store(ms);
      trace_now();
      restart_report::library_ready();
    }
  }
};

service_factory_single_t<StageClock> g_stage_clock;

}  // namespace

Times times() noexcept {
  return Times{.created_ms = created_ms(),
               .components_ms = reached(g_components),
               .config_ms = reached(g_config),
               .ui_ms = reached(g_ui),
               .library_ms = reached(g_library)};
}

void trace_again() noexcept {
  trace_now();
}

}  // namespace foc::startup_stages
