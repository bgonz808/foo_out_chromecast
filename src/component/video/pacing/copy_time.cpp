#include "copy_time.h"

#include <Psapi.h>
#include <intrin.h>
#include <timeapi.h>

#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <vector>

#include "component/video/video_board.h"
#include "core/video/host/import_redirect.h"
#include "core/video/host/step_rules.h"

namespace foc {
namespace {

constexpr std::int64_t kMillisPerSecond = 1000;
// A timer this often or more often is a frame's (as with the waits: copy_graphics.cpp).
constexpr UINT kFrameTimerMs = 50;

// NOLINTBEGIN(cppcoreguidelines-pro-type-union-access): LARGE_INTEGER is Windows' union
std::int64_t ticks_per_second() noexcept {
  static const std::int64_t frequency = [] {
    LARGE_INTEGER answer{};
    QueryPerformanceFrequency(&answer);
    return std::max<std::int64_t>(answer.QuadPart, 1);
  }();
  return frequency;
}

std::int64_t real_ticks() noexcept {
  LARGE_INTEGER now{};
  QueryPerformanceCounter(&now);
  return now.QuadPart;
}
// NOLINTEND(cppcoreguidelines-pro-type-union-access)

// Whole seconds and the rest apart: nothing overflows.
std::int64_t to_milliseconds(std::int64_t ticks) noexcept {
  const std::int64_t frequency = ticks_per_second();
  return ((ticks / frequency) * kMillisPerSecond) + (((ticks % frequency) * kMillisPerSecond) / frequency);
}

std::array<CopyClock, kCopyClocks>& clocks() noexcept {
  static std::array<CopyClock, kCopyClocks> all;
  return all;
}

// The clock of the copy a call was made from (`caller`: an address in its image); null
// if it came from elsewhere.
CopyClock* copy_of(const void* caller) noexcept {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an address, compared with an image's
  const auto address = reinterpret_cast<std::uintptr_t>(caller);
  for (CopyClock& clock : clocks()) {
    if (!clock.claimed()) {
      break;
    }
    if (clock.holds(address)) {
      return &clock;
    }
  }
  return nullptr;
}

// The clock answering a call made from `caller`: its copy's, if that has been stepped.
// Null: Windows' own counters answer.
CopyClock* clock_of(const void* caller) noexcept {
  CopyClock* clock = copy_of(caller);
  return clock == nullptr || clock->real() ? nullptr : clock;
}

// ---- The counters, as a copy asks for them.

BOOL WINAPI performance_counter(LARGE_INTEGER* count) {
  const CopyClock* clock = clock_of(_ReturnAddress());
  if (clock == nullptr || count == nullptr) {
    return QueryPerformanceCounter(count);
  }
  count->QuadPart = clock->ticks();  // NOLINT(cppcoreguidelines-pro-type-union-access)
  return TRUE;
}

// The C++ library's (std::chrono::steady_clock reads it): MSVCP140's _Query_perf_counter.
long long __cdecl library_counter() {
  const CopyClock* clock = clock_of(_ReturnAddress());
  return clock != nullptr ? clock->ticks() : real_ticks();
}

DWORD WINAPI tick_count() {
  const CopyClock* clock = clock_of(_ReturnAddress());
  return clock != nullptr ? static_cast<DWORD>(clock->milliseconds()) : GetTickCount();
}

ULONGLONG WINAPI tick_count_64() {
  const CopyClock* clock = clock_of(_ReturnAddress());
  return clock != nullptr ? clock->milliseconds() : GetTickCount64();
}

DWORD WINAPI media_time() {
  const CopyClock* clock = clock_of(_ReturnAddress());
  return clock != nullptr ? clock->media_milliseconds() : timeGetTime();
}

// ---- The timers: remembered per thread (a timer is its thread's), so that a frame's
// can be fired when a frame is wanted.

struct Timer {
  HWND window = nullptr;
  UINT_PTR id = 0;
  UINT every_ms = 0;
  TIMERPROC call = nullptr;
};
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): each thread's own timers
thread_local std::vector<Timer> t_timers;

void forget(HWND window, UINT_PTR id) {
  std::erase_if(t_timers, [&](const Timer& timer) { return timer.window == window && timer.id == id; });
}

// How a visualizer paces itself, said once for each period (the log is where it is looked up).
void note_period(const char* what, UINT every_ms) {
  constexpr std::size_t kNoted = 8;
  static Mutex mutex;
  static std::array<UINT, kNoted> noted{};
  static std::size_t count = 0;
  {
    const MutexLock lock(mutex);
    if (count == kNoted || std::find(noted.begin(), noted.begin() + static_cast<std::ptrdiff_t>(count),
                                     every_ms) != noted.begin() + static_cast<std::ptrdiff_t>(count)) {
      return;
    }
    noted.at(count++) = every_ms;
  }
  VideoBoard::instance().add_event(std::string("Timing: a visualizer set ") + what + " " +
                                   std::to_string(every_ms) + " ms");
}

UINT_PTR WINAPI set_timer(HWND window, UINT_PTR id, UINT every_ms, TIMERPROC call) {
  const UINT_PTR set = SetTimer(window, id, every_ms, call);
  if (set == 0) {
    return 0;
  }
  const UINT_PTR key = window != nullptr ? id : set;  // a timer without a window is named by Windows
  forget(window, key);
  t_timers.push_back(Timer{.window = window, .id = key, .every_ms = every_ms, .call = call});
  note_period("a timer every", every_ms);
  return set;
}

BOOL WINAPI kill_timer(HWND window, UINT_PTR id) {
  forget(window, id);
  return KillTimer(window, id);
}

// ---- Waitable timers (SetWaitableTimer): a visualizer may pace itself with one, and
// wait for it as long as it takes (MilkDrop 2, with a stop and a wake: step_rules.h). Each
// set for a frame's pause is remembered while set, process-wide (one thread sets it, another
// waits); a copy keeps one or two, so a few are kept and the oldest written over. The handle
// may be closed and its number used again: a wait asks Windows whether it is a timer still.
struct FrameTimer {
  HANDLE handle = nullptr;
  std::uint32_t pause_ms = 0;
};
constexpr std::size_t kFrameTimers = 8;
class FrameTimers {
 public:
  void remember(HANDLE timer, std::uint32_t pause_ms) {
    const MutexLock lock(mutex_);
    FrameTimer* slot = nullptr;
    for (FrameTimer& known : timers_) {
      if (known.handle == timer) {
        slot = &known;
        break;
      }
    }
    if (slot == nullptr) {
      if (pause_ms == 0) {
        return;
      }
      slot = &timers_.at(next_);
      next_ = (next_ + 1) % timers_.size();
    }
    *slot = pause_ms == 0 ? FrameTimer{} : FrameTimer{.handle = timer, .pause_ms = pause_ms};
    std::size_t set = 0;
    for (const FrameTimer& known : timers_) {
      set += known.handle != nullptr ? 1 : 0;
    }
    set_.store(set, std::memory_order_relaxed);
  }
  [[nodiscard]] std::uint32_t pause_ms(HANDLE timer) {
    if (timer == nullptr || set_.load(std::memory_order_relaxed) == 0) {
      return 0;  // (no copy paces itself so: every wait of every copy asks)
    }
    const MutexLock lock(mutex_);
    for (const FrameTimer& known : timers_) {
      if (known.handle == timer) {
        return known.pause_ms;
      }
    }
    return 0;
  }

 private:
  Mutex mutex_;
  std::array<FrameTimer, kFrameTimers> timers_ FOC_GUARDED_BY(mutex_){};
  std::size_t next_ FOC_GUARDED_BY(mutex_) = 0;
  std::atomic<std::size_t> set_{0};
};

FrameTimers& frame_timers() noexcept {
  static FrameTimers all;
  return all;
}

// A copy's timer was set (`set`: Windows' answer). One that calls back (an APC on the thread
// that set it) is waited for as set: a pause made instead would not call it.
void note_waitable_timer(HANDLE timer, BOOL set, const LARGE_INTEGER* due, LONG period_ms,
                         PTIMERAPCROUTINE completion) {
  if (set == FALSE || timer == nullptr) {
    return;
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access): LARGE_INTEGER is Windows' union
  const std::uint32_t pause = completion != nullptr || due == nullptr
                                  ? 0
                                  : video::step_rules::timer_pause_ms(due->QuadPart, period_ms);
  const bool frame = pause != 0 && pause <= kFrameTimerMs;
  try {
    frame_timers().remember(timer, frame ? pause : 0);
  } catch (...) {  // NOLINT(bugprone-empty-catch): unremembered, it is waited for as set, as before
  }
  if (frame) {
    note_period(period_ms > 0 ? "a waitable timer every" : "a waitable timer, once, in", pause);
  }
}

BOOL WINAPI set_waitable_timer(HANDLE timer, const LARGE_INTEGER* due, LONG period_ms,
                               PTIMERAPCROUTINE completion, LPVOID argument, BOOL resume) {
  const BOOL set = SetWaitableTimer(timer, due, period_ms, completion, argument, resume);
  note_waitable_timer(timer, set, due, period_ms, completion);
  return set;
}

BOOL WINAPI set_waitable_timer_ex(HANDLE timer, const LARGE_INTEGER* due, LONG period_ms,
                                  PTIMERAPCROUTINE completion, LPVOID argument, PREASON_CONTEXT wake,
                                  ULONG tolerable_delay) {
  const BOOL set = SetWaitableTimerEx(timer, due, period_ms, completion, argument, wake, tolerable_delay);
  note_waitable_timer(timer, set, due, period_ms, completion);
  return set;
}

BOOL WINAPI cancel_waitable_timer(HANDLE timer) {
  try {
    frame_timers().remember(timer, 0);
  } catch (...) {  // NOLINT(bugprone-empty-catch): a timer not set is not waited for
  }
  return CancelWaitableTimer(timer);
}

// ---- A timer on the thread pool (CreateTimerQueueTimer): a visualizer may pause
// between frames with one (projectM sets one, once, 10 ms on, after every frame: its
// frame rate limit). While its copy is stepped such a pause (50 ms or less) is over at
// once, as its waits are (copy_graphics.cpp): the copy is held where it finishes a
// picture instead. "At once" is not a timer due in 0 ms - measured, that still comes
// 9.5 ms later - but the timer's work handed to the pool now; the timer itself is set as
// asked (its handle is the visualizer's to keep) and finds its work done.
struct Once {
  WAITORTIMERCALLBACK call = nullptr;
  PVOID parameter = nullptr;
  std::atomic<bool> done{false};
  std::atomic<int> holders{2};  // the work handed to the pool, and the timer
};

// The pauses' records are kept here, a few, and used again: one is needed for every
// frame projectM draws, and made on the heap that was its every allocation - 19 a second
// of the 39 a cast of it made (measured 2026-12-06). One is out for ~10 ms: more at once
// than kept (never seen) come from the heap.
struct OnceSlot {
  Once once;
  std::atomic<bool> taken{false};
};
constexpr std::size_t kOnceSlots = 8;
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the pool itself
std::array<OnceSlot, kOnceSlots> g_once_slots;

// NOLINTBEGIN(cppcoreguidelines-owning-memory): shared by two callbacks Windows makes; the last gives it back
Once* take_once(WAITORTIMERCALLBACK call, PVOID parameter) {
  for (OnceSlot& slot : g_once_slots) {
    bool free = false;
    if (slot.taken.compare_exchange_strong(free, true, std::memory_order_acquire)) {
      slot.once.call = call;
      slot.once.parameter = parameter;
      slot.once.done.store(false, std::memory_order_relaxed);
      slot.once.holders.store(2, std::memory_order_relaxed);
      return &slot.once;
    }
  }
  return new Once{.call = call, .parameter = parameter};
}

void give_back(const Once* once) {
  for (OnceSlot& slot : g_once_slots) {
    if (&slot.once == once) {
      slot.taken.store(false, std::memory_order_release);
      return;
    }
  }
  delete once;
}

void run_once(Once* once) {
  if (!once->done.exchange(true)) {
    once->call(once->parameter, TRUE);
  }
  if (once->holders.fetch_sub(1) == 1) {
    give_back(once);
  }
}

void CALLBACK once_timer(PVOID context, BOOLEAN /*fired*/) {
  run_once(static_cast<Once*>(context));
}

DWORD WINAPI once_work(PVOID context) {
  run_once(static_cast<Once*>(context));
  return 0;
}

BOOL WINAPI queue_timer(PHANDLE timer, HANDLE queue, WAITORTIMERCALLBACK call, PVOID parameter, DWORD due_ms,
                        DWORD every_ms, ULONG flags) {
  const CopyClock* copy = copy_of(_ReturnAddress());
  note_period(every_ms != 0 ? "a thread pool timer every" : "a thread pool timer, once, in",
              every_ms != 0 ? every_ms : due_ms);
  const bool pause =
      copy != nullptr && copy->stepping() && call != nullptr && every_ms == 0 && due_ms <= kFrameTimerMs;
  if (!pause) {
    return CreateTimerQueueTimer(timer, queue, call, parameter, due_ms, every_ms, flags);
  }
  Once* once = take_once(call, parameter);
  if (CreateTimerQueueTimer(timer, queue, &once_timer, once, due_ms, 0, flags) == FALSE) {
    give_back(once);
    return FALSE;
  }
  if (QueueUserWorkItem(&once_work, once, WT_EXECUTEDEFAULT) == FALSE) {
    once->holders.fetch_sub(1);  // (the timer does it, when its time comes)
  }
  return TRUE;
}
// NOLINTEND(cppcoreguidelines-owning-memory)

}  // namespace

void CopyClock::claim(std::uintptr_t begin, std::uintptr_t size) noexcept {
  const std::int64_t now = to_milliseconds(real_ticks());
  milliseconds_at_zero_ = static_cast<std::int64_t>(GetTickCount64()) - now;
  media_at_zero_ = timeGetTime() - static_cast<std::uint32_t>(now);
  begin_.store(begin, std::memory_order_relaxed);
  size_.store(size, std::memory_order_relaxed);
}

std::int64_t CopyClock::ticks() const noexcept {
  return counter_.at(real_ticks());
}

std::uint64_t CopyClock::milliseconds() const noexcept {
  return static_cast<std::uint64_t>(to_milliseconds(ticks()) + milliseconds_at_zero_);
}

std::uint32_t CopyClock::media_milliseconds() const noexcept {
  return static_cast<std::uint32_t>(to_milliseconds(ticks())) + media_at_zero_;
}

void CopyClock::step(double seconds, double frame) {
  const std::int64_t per_second = ticks_per_second();
  counter_.step(seconds, real_ticks(), per_second, std::llround(frame * static_cast<double>(per_second)));
  told_.store(false, std::memory_order_relaxed);
}

bool CopyClock::let_pass(std::chrono::microseconds pause) {
  constexpr std::int64_t kMicrosPerSecond = 1'000'000;
  return video::step_rules::waits_for_its_clock(counter_.stepped(), told_.load(std::memory_order_relaxed)) &&
         counter_.let_pass((pause.count() * ticks_per_second()) / kMicrosPerSecond);
}

std::uint32_t frame_timer_pause_ms(HANDLE timer) noexcept {
  try {
    return frame_timers().pause_ms(timer);
  } catch (...) {
    return 0;  // (not known: waited for as set)
  }
}

void note_copy_told_time(const void* caller) noexcept {
  if (CopyClock* clock = copy_of(caller); clock != nullptr) {
    clock->note_told();
  }
}

bool let_copy_time_pass(const void* caller, std::chrono::microseconds pause) {
  CopyClock* clock = clock_of(caller);
  return clock != nullptr && clock->stepping() && clock->let_pass(pause);
}

void CopyClock::run() {
  counter_.run(real_ticks());
}

CopyClock* watch_copy_time(HMODULE copy) {
  CopyClock* clock = nullptr;
  MODULEINFO image{};
  if (K32GetModuleInformation(GetCurrentProcess(), copy, &image, sizeof(image)) != 0) {
    static Mutex mutex;
    const MutexLock lock(mutex);
    for (CopyClock& candidate : clocks()) {
      if (!candidate.claimed()) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): where the image lies
        candidate.claim(reinterpret_cast<std::uintptr_t>(image.lpBaseOfDll), image.SizeOfImage);
        clock = &candidate;
        break;
      }
    }
  }
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): functions as untyped addresses
  constexpr std::size_t kRedirects = 18;
  const std::array<video::ImportRedirect, kRedirects> redirects{
      video::ImportRedirect{.library = "KERNEL32.dll",
                            .function = "QueryPerformanceCounter",
                            .replacement = reinterpret_cast<void*>(&performance_counter)},
      video::ImportRedirect{.library = "api-ms-win-core-profile-l1-1-0.dll",
                            .function = "QueryPerformanceCounter",
                            .replacement = reinterpret_cast<void*>(&performance_counter)},
      video::ImportRedirect{.library = "MSVCP140.dll",
                            .function = "_Query_perf_counter",
                            .replacement = reinterpret_cast<void*>(&library_counter)},
      video::ImportRedirect{.library = "KERNEL32.dll",
                            .function = "GetTickCount",
                            .replacement = reinterpret_cast<void*>(&tick_count)},
      video::ImportRedirect{.library = "api-ms-win-core-sysinfo-l1-1-0.dll",
                            .function = "GetTickCount",
                            .replacement = reinterpret_cast<void*>(&tick_count)},
      video::ImportRedirect{.library = "KERNEL32.dll",
                            .function = "GetTickCount64",
                            .replacement = reinterpret_cast<void*>(&tick_count_64)},
      video::ImportRedirect{.library = "api-ms-win-core-sysinfo-l1-1-0.dll",
                            .function = "GetTickCount64",
                            .replacement = reinterpret_cast<void*>(&tick_count_64)},
      video::ImportRedirect{.library = "WINMM.dll",
                            .function = "timeGetTime",
                            .replacement = reinterpret_cast<void*>(&media_time)},
      video::ImportRedirect{.library = "USER32.dll",
                            .function = "SetTimer",
                            .replacement = reinterpret_cast<void*>(&set_timer)},
      video::ImportRedirect{.library = "USER32.dll",
                            .function = "KillTimer",
                            .replacement = reinterpret_cast<void*>(&kill_timer)},
      video::ImportRedirect{.library = "KERNEL32.dll",
                            .function = "CreateTimerQueueTimer",
                            .replacement = reinterpret_cast<void*>(&queue_timer)},
      video::ImportRedirect{.library = "api-ms-win-core-threadpool-legacy-l1-1-0.dll",
                            .function = "CreateTimerQueueTimer",
                            .replacement = reinterpret_cast<void*>(&queue_timer)},
      video::ImportRedirect{.library = "KERNEL32.dll",
                            .function = "SetWaitableTimer",
                            .replacement = reinterpret_cast<void*>(&set_waitable_timer)},
      video::ImportRedirect{.library = "api-ms-win-core-synch-l1-1-0.dll",
                            .function = "SetWaitableTimer",
                            .replacement = reinterpret_cast<void*>(&set_waitable_timer)},
      video::ImportRedirect{.library = "KERNEL32.dll",
                            .function = "SetWaitableTimerEx",
                            .replacement = reinterpret_cast<void*>(&set_waitable_timer_ex)},
      video::ImportRedirect{.library = "api-ms-win-core-synch-l1-1-0.dll",
                            .function = "SetWaitableTimerEx",
                            .replacement = reinterpret_cast<void*>(&set_waitable_timer_ex)},
      video::ImportRedirect{.library = "KERNEL32.dll",
                            .function = "CancelWaitableTimer",
                            .replacement = reinterpret_cast<void*>(&cancel_waitable_timer)},
      video::ImportRedirect{.library = "api-ms-win-core-synch-l1-1-0.dll",
                            .function = "CancelWaitableTimer",
                            .replacement = reinterpret_cast<void*>(&cancel_waitable_timer)}};
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  (void)video::redirect_imports(copy, redirects);
  return clock;
}

std::size_t fire_frame_timers(HWND root) {
  if (root == nullptr) {
    return 0;
  }
  std::erase_if(t_timers,
                [](const Timer& timer) { return timer.window != nullptr && IsWindow(timer.window) == 0; });
  // Fired from a copy of the list as it is now (what a timer does may set and stop
  // timers). A visualizer keeps one or two: the copy is on the stack, not the heap, as
  // this runs every frame; only a thread with more than kOnStack timers makes one there.
  constexpr std::size_t kOnStack = 16;
  std::array<Timer, kOnStack> on_stack{};
  std::vector<Timer> many;
  std::span<const Timer> timers;
  if (t_timers.size() <= kOnStack) {
    std::ranges::copy(t_timers, on_stack.begin());
    timers = std::span<const Timer>(on_stack).first(t_timers.size());
  } else {
    many = t_timers;
    timers = many;
  }
  std::size_t fired = 0;
  for (const Timer& timer : timers) {
    if (timer.every_ms > kFrameTimerMs || timer.window == nullptr ||
        (timer.window != root && IsChild(root, timer.window) == 0)) {
      continue;
    }
    if (timer.call != nullptr) {
      timer.call(timer.window, WM_TIMER, timer.id, GetTickCount());
    } else {
      SendMessageW(timer.window, WM_TIMER, timer.id, 0);
    }
    ++fired;
  }
  return fired;
}

}  // namespace foc
