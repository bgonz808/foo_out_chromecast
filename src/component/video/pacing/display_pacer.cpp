#include "display_pacer.h"

#include <Windows.h>

#include <dwmapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>

#include "core/thread_name.h"

namespace foc {
namespace {

using Clock = DisplayPacer::Clock;

// The display's refreshes as the compositor reports them: the last one, and how far
// apart they are. When it cannot say: 60 a second, from now.
struct Refreshes {
  Clock::time_point last;
  Clock::duration period{};
};

Refreshes refreshes() {
  constexpr std::chrono::microseconds kSixtieth{16667};
  DWM_TIMING_INFO timing{};
  timing.cbSize = sizeof(timing);
  LARGE_INTEGER frequency{};
  LARGE_INTEGER counter{};
  if (DwmGetCompositionTimingInfo(nullptr, &timing) < 0 || QueryPerformanceFrequency(&frequency) == 0 ||
      timing.qpcRefreshPeriod == 0 || QueryPerformanceCounter(&counter) == 0) {
    return Refreshes{.last = Clock::now(), .period = kSixtieth};
  }
  const Clock::time_point now = Clock::now();
  const auto to_duration = [&frequency](std::int64_t ticks) {
    return std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double>(static_cast<double>(ticks) / static_cast<double>(frequency.QuadPart)));
  };
  const auto since_refresh =
      static_cast<std::int64_t>(counter.QuadPart) - static_cast<std::int64_t>(timing.qpcVBlank);
  return Refreshes{.last = now - to_duration(since_refresh),
                   .period = to_duration(static_cast<std::int64_t>(timing.qpcRefreshPeriod))};
}

// Sets `timer` to go off at `when` (now, if that has passed).
bool set_timer(HANDLE timer, Clock::time_point when) {
  constexpr long long kNanosecondsPerTick = 100;
  LARGE_INTEGER due{};
  due.QuadPart = -std::max<long long>(
                     std::chrono::duration_cast<std::chrono::nanoseconds>(when - Clock::now()).count(), 0) /
                 kNanosecondsPerTick;
  return SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) != 0;
}

}  // namespace

DisplayPacer::DisplayPacer(HWND window, UINT message, int pictures_per_second)
    : window_(window), message_(message), rate_(pictures_per_second) {
  begin();
}

DisplayPacer::DisplayPacer(HANDLE event, int pictures_per_second)
    : event_(event), rate_(pictures_per_second) {
  begin();
}

void DisplayPacer::begin() {
  stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  changed_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  if (stop_ != nullptr && changed_ != nullptr && timer_ != nullptr) {
    thread_ = std::thread([this] { run(); });
  }
}

DisplayPacer::~DisplayPacer() {
  if (stop_ != nullptr) {
    SetEvent(stop_);
  }
  if (thread_.joinable()) {
    thread_.join();
  }
  for (HANDLE handle : {timer_, changed_, stop_}) {
    if (handle != nullptr) {
      CloseHandle(handle);
    }
  }
}

void DisplayPacer::set_rate(int pictures_per_second) noexcept {
  if (rate_.exchange(pictures_per_second) != pictures_per_second && changed_ != nullptr) {
    SetEvent(changed_);
  }
}

void DisplayPacer::run() {
  name_this_thread(L"foo_out_chromecast: preview pacer");
  // Just after the refresh: the compositor has taken the picture before; ours, painted
  // now, makes the next refresh with time to spare.
  constexpr std::chrono::microseconds kAfterRefresh{1000};
  const std::array<HANDLE, 3> waits{stop_, changed_, timer_};
  constexpr DWORD kStopped = WAIT_OBJECT_0;
  constexpr DWORD kChanged = WAIT_OBJECT_0 + 1;
  Clock::time_point next;  // the next picture's moment; none: from the next refresh
  while (true) {
    const int rate = rate_.load();
    if (rate <= 0) {
      next = {};
      const DWORD woke = WaitForMultipleObjects(2, waits.data(), FALSE, INFINITE);  // stop or a new rate
      if (woke == kStopped) {
        return;
      }
      continue;
    }
    const Refreshes display = refreshes();
    const double per_refresh = std::chrono::duration<double>(display.period).count();
    const auto refreshes_apart =
        std::max<long long>(1, std::llround(1.0 / (static_cast<double>(rate) * per_refresh)));
    const Clock::duration every = display.period * refreshes_apart;
    const Clock::time_point now = Clock::now();
    if (next == Clock::time_point{} || next < now - every || next > now + (every * 2)) {
      next = display.last + (display.period * ((now - display.last) / display.period + 1)) + kAfterRefresh;
    } else {
      // Kept on the refreshes (the display's clock and ours drift apart slowly).
      const auto refresh = std::llround(
          std::chrono::duration<double>(next - kAfterRefresh - display.last).count() / per_refresh);
      next = display.last + (display.period * refresh) + kAfterRefresh;
    }
    if (!set_timer(timer_, next)) {
      return;
    }
    const DWORD woke =
        WaitForMultipleObjects(static_cast<DWORD>(waits.size()), waits.data(), FALSE, INFINITE);
    if (woke == kStopped) {
      return;
    }
    if (woke == kChanged) {
      next = {};
      continue;
    }
    following_.store((next + every).time_since_epoch().count());  // the picture after this one
    if (event_ != nullptr) {
      SetEvent(event_);
    } else {
      PostMessageW(window_, message_, 0, 0);
    }
    next += every;
  }
}

}  // namespace foc
