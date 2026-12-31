#include "bridge.h"

#include <SDK/foobar2000.h>

#include <SDK/timer.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

#include "../status.h"
#include "core/log.h"
#include "core/net.h"
#include "core/timing/restart_bridge.h"
#include "startup_stages.h"

namespace foc::bridge {
namespace {

constexpr const char* kHistoryKey = "foo_out_chromecast.restart_history";
// {5d1d3c0a-7b0e-4f0e-9a44-2f6f6f0c8e31}
constexpr GUID kRestartCommand = {
    0x5d1d3c0a, 0x7b0e, 0x4f0e, {0x9a, 0x44, 0x2f, 0x6f, 0x6f, 0x0c, 0x8e, 0x31}};

constexpr double kLookSeconds = 0.1;
constexpr double kMsPerSecond = 1000.0;
// The device is taken to hold the bridge when it is within this of it (a send is a batch).
constexpr std::uint32_t kNearMs = 300;
// How long the filling may take before foobar2000 restarts anyway: the sound comes several
// times faster than it plays, so half the bridge's own length and a few seconds.
constexpr std::uint32_t kLeastWaitMs = 3000;

std::atomic<std::uint32_t> g_wanted{0};
std::atomic<std::uint32_t> g_held{0};
std::mutex g_wake_mutex;
std::shared_ptr<const Event> g_wake;            // guarded by g_wake_mutex
std::chrono::steady_clock::time_point g_began;  // main thread

void wake_output() {
  const std::scoped_lock<std::mutex> lock(g_wake_mutex);
  if (g_wake != nullptr) {
    g_wake->set();
  }
}

restart_bridge::History history() {
  return restart_bridge::decode(fb2k::configStore::get()->getConfigString(kHistoryKey)->c_str());
}

std::uint32_t since_began_ms() {
  return static_cast<std::uint32_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_began)
          .count());
}

void restart_now(const char* why) {
  log(LogLevel::Info, "restart: the device holds {:.2f} s of {:.2f} s of sound after {:.2f} s, {}",
      g_held.load() / kMsPerSecond, g_wanted.load() / kMsPerSecond, since_began_ms() / kMsPerSecond, why);
  if (!standard_commands::main_restart()) {
    g_wanted.store(0);  // foobar2000 did not restart: the device's buffer goes back to its setting
    wake_output();
  }
}

// Every kLookSeconds while the bridge fills. Main thread.
void look() {
  const std::uint32_t wanted = g_wanted.load();
  if (wanted == 0) {
    return;
  }
  if (!StatusBoard::instance().active()) {
    restart_now("the cast ended; restarting");
  } else if (g_held.load() + kNearMs >= wanted) {
    restart_now("enough; restarting");
  } else if (since_began_ms() >= (wanted / 2) + kLeastWaitMs) {
    restart_now("not enough in time; restarting anyway");
  } else {
    fb2k::callLater(kLookSeconds, [] { look(); });
  }
}

void bridge_and_restart() {
  if (g_wanted.load() != 0) {
    return;  // on its way
  }
  if (!StatusBoard::instance().active()) {
    (void)standard_commands::main_restart();  // nothing is cast: a plain restart
    return;
  }
  const startup_stages::Times stages = startup_stages::times();
  const std::uint32_t target =
      restart_bridge::target_ms(history(), static_cast<std::uint32_t>(stages.ui_ms.value_or(0)));
  g_began = std::chrono::steady_clock::now();
  g_held.store(0);
  g_wanted.store(target);
  log(LogLevel::Info, "restart: sending the device {:.2f} s of sound to play while foobar2000 restarts",
      target / kMsPerSecond);
  wake_output();
  fb2k::callLater(kLookSeconds, [] { look(); });
}

// The SDK's service classes and registration macros expand to code this project's
// lint rules would reject.
// NOLINTBEGIN
class RestartCommand : public mainmenu_commands {
 public:
  t_uint32 get_command_count() override { return 1; }
  GUID get_command(t_uint32) override { return kRestartCommand; }
  void get_name(t_uint32, pfc::string_base& out) override { out = "Restart and keep casting"; }
  bool get_description(t_uint32, pfc::string_base& out) override {
    out =
        "Restarts foobar2000. A playing Chromecast first gets enough sound to last until foobar2000 is "
        "back.";
    return true;
  }
  // Shown with Shift held (and to keyboard shortcuts and the command line): foobar2000's own
  // restarts are what the bridge is for; this one is for trying it.
  bool get_display(t_uint32 index, pfc::string_base& text, t_uint32& flags) override {
    get_name(index, text);
    flags = flag_defaulthidden;
    return true;
  }
  GUID get_parent() override { return mainmenu_groups::file_etc_exit; }
  void execute(t_uint32, service_ptr_t<service_base>) override { bridge_and_restart(); }
};

mainmenu_commands_factory_t<RestartCommand> g_restart_command;
// NOLINTEND

}  // namespace

std::uint32_t wanted_ms() noexcept {
  return g_wanted.load();
}

void set_wake(std::shared_ptr<const Event> wake) {
  const std::scoped_lock<std::mutex> lock(g_wake_mutex);
  g_wake = std::move(wake);
}

void forget_wake(const std::shared_ptr<const Event>& wake) noexcept {
  const std::scoped_lock<std::mutex> lock(g_wake_mutex);
  if (g_wake == wake) {
    g_wake = nullptr;
  }
}

void progress(std::uint32_t held_ms) noexcept {
  g_held.store(held_ms);
}

void restart_took(std::uint32_t restart_ms) {
  const restart_bridge::History next = restart_bridge::with(history(), restart_ms);
  fb2k::configStore::get()->setConfigString(kHistoryKey, restart_bridge::encode(next).c_str());
}

}  // namespace foc::bridge
