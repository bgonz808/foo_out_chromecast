#include "let_go_timer.h"

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <utility>

#include "core/attributes.h"
#include "core/sync.h"

namespace foc {
namespace {

// The system's call, on a pool thread (its calling convention: 32-bit builds differ), on to
// the owner's.
void CALLBACK timer_callback(PTP_CALLBACK_INSTANCE /*instance*/, void* context,
                             PTP_TIMER /*timer*/) noexcept {
  LetGoTimer::fire(context);
}

}  // namespace

LetGoTimer::LetGoTimer(std::function<void()> on_time FOC_LIFETIMEBOUND)
    : on_time_(std::move(on_time)), timer_(CreateThreadpoolTimer(&timer_callback, this, nullptr)) {}

LetGoTimer::~LetGoTimer() {
  stop();
}

void LetGoTimer::fire(void* context) noexcept {
  try {
    static_cast<LetGoTimer*>(context)->on_time_();
  } catch (...) {
    (void)0;  // (the owner's look failed: it will be armed again when the thing is next idle)
  }
}

void LetGoTimer::arm(std::chrono::milliseconds wait) noexcept {
  constexpr std::int64_t kHundredNanosecondsPerMillisecond = 10'000;
  constexpr DWORD kWindowMs = 1000;                 // how late the system may call: served with other timers
  constexpr std::uint64_t kLowHalf = 0xFFFF'FFFFU;  // a FILETIME's two 32-bit halves
  constexpr unsigned kHalfBits = 32;
  const MutexLock lock(mutex_);
  if (timer_ == nullptr) {
    return;
  }
  auto* const timer = static_cast<PTP_TIMER>(timer_);
  // Relative time: negative, in 100 ns units.
  const std::int64_t due = -std::max<std::int64_t>(wait.count(), 0) * kHundredNanosecondsPerMillisecond;
  FILETIME when{};
  when.dwLowDateTime = static_cast<DWORD>(static_cast<std::uint64_t>(due) & kLowHalf);
  when.dwHighDateTime = static_cast<DWORD>(static_cast<std::uint64_t>(due) >> kHalfBits);
  SetThreadpoolTimer(timer, &when, 0, kWindowMs);
}

void LetGoTimer::cancel() noexcept {
  const MutexLock lock(mutex_);
  if (timer_ != nullptr) {
    SetThreadpoolTimer(static_cast<PTP_TIMER>(timer_), nullptr, 0, 0);
  }
}

void LetGoTimer::stop() noexcept {
  PTP_TIMER timer = nullptr;
  {
    const MutexLock lock(mutex_);
    timer = static_cast<PTP_TIMER>(std::exchange(timer_, nullptr));
  }
  if (timer != nullptr) {
    SetThreadpoolTimer(timer, nullptr, 0, 0);
    WaitForThreadpoolTimerCallbacks(timer, TRUE);  // (outside the lock: a call running may arm)
    CloseThreadpoolTimer(timer);
  }
}

}  // namespace foc
