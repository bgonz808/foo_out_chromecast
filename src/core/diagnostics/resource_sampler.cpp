#include "resource_sampler.h"

#include <Windows.h>

#include <Psapi.h>

#include <atomic>
#include <chrono>
#include <cstdint>

#include "core/diagnostics/moved_bytes.h"
#include "core/diagnostics/own_heap.h"
#include "core/diagnostics/own_threads.h"
#include "core/sync.h"
#include "core/trace.h"

namespace foc::resource_sampler {
namespace {

std::uint64_t ticks(const FILETIME& time) noexcept {
  constexpr unsigned kHighShift = 32;
  return (static_cast<std::uint64_t>(time.dwHighDateTime) << kHighShift) | time.dwLowDateTime;
}

// One sample, written (a thread pool thread's: never the UI's).
void take(std::uint32_t period_ms) noexcept {
  HANDLE process = GetCurrentProcess();
  trace::ResourcesSample sample{.period_ms = period_ms};
  ULONG64 cycles = 0;
  if (QueryProcessCycleTime(process, &cycles) != 0) {
    sample.process_cycles = cycles;
  }
  FILETIME created{};
  FILETIME exited{};
  FILETIME kernel{};
  FILETIME user{};
  if (GetProcessTimes(process, &created, &exited, &kernel, &user) != 0) {
    sample.process_cpu_100ns = ticks(kernel) + ticks(user);
  }
  const own_threads::Figures threads = own_threads::figures();
  sample.ours_cpu_100ns = threads.ticks;
  sample.our_threads = threads.threads;
  PROCESS_MEMORY_COUNTERS_EX memory{};
  memory.cb = sizeof(memory);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the extended form of the same structure
  if (GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)) !=
      0) {
    sample.private_bytes = memory.PrivateUsage;
    sample.working_set_bytes = memory.WorkingSetSize;
    sample.page_faults = memory.PageFaultCount;
  }
  DWORD handles = 0;
  if (GetProcessHandleCount(process, &handles) != 0) {
    sample.handles = handles;
  }
  sample.gdi_objects = GetGuiResources(process, GR_GDIOBJECTS);
  sample.user_objects = GetGuiResources(process, GR_USEROBJECTS);
  const own_heap::Figures heap = own_heap::figures();
  sample.heap_bytes = static_cast<std::uint64_t>(heap.bytes);
  sample.heap_blocks = static_cast<std::uint64_t>(heap.blocks);
  sample.allocations = heap.allocations;
  sample.requested_bytes = heap.requested;
  sample.copied = moved::totals();
  trace::resources(sample);
}

class Sampler {
 public:
  static Sampler& instance() {
    static Sampler sampler;
    return sampler;
  }

  void follow(bool on, std::chrono::milliseconds period) noexcept FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    if (!on) {
      close();
      return;
    }
    if (timer_ != nullptr && period == period_) {
      return;
    }
    close();
    period_ = period;
    period_ms_.store(period.count(), std::memory_order_relaxed);
    timer_ = CreateThreadpoolTimer(&tick, this, nullptr);
    if (timer_ == nullptr) {
      return;
    }
    // At once, then every period; the window lets Windows wake us with other timers.
    constexpr DWORD kWindowShare = 10;  // a tenth of the period
    FILETIME due{};                     // zero: due now
    const auto every = static_cast<DWORD>(period.count());
    SetThreadpoolTimer(timer_, &due, every, every / kWindowShare);
  }

 private:
  Sampler() = default;

  static void CALLBACK tick(PTP_CALLBACK_INSTANCE /*instance*/, PVOID context, PTP_TIMER /*timer*/) {
    const auto* sampler = static_cast<const Sampler*>(context);
    take(static_cast<std::uint32_t>(sampler->period_ms_.load(std::memory_order_relaxed)));
  }

  // The timer stopped, every tick it started finished, and closed.
  void close() noexcept FOC_REQUIRES(mutex_) {
    if (timer_ == nullptr) {
      return;
    }
    SetThreadpoolTimer(timer_, nullptr, 0, 0);
    WaitForThreadpoolTimerCallbacks(timer_, TRUE);
    CloseThreadpoolTimer(timer_);
    timer_ = nullptr;
  }

  Mutex mutex_;
  PTP_TIMER timer_ FOC_GUARDED_BY(mutex_) = nullptr;
  std::chrono::milliseconds period_ FOC_GUARDED_BY(mutex_){0};
  std::atomic<std::int64_t> period_ms_{0};
};

}  // namespace

void follow(bool on, std::chrono::milliseconds period) noexcept {
  Sampler::instance().follow(on, period);
}

}  // namespace foc::resource_sampler
