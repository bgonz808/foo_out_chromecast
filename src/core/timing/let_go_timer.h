// The wait before something idle is let go: armed when it falls idle, it calls once, on a
// thread of the system's pool, after the wait - unless armed again first (the wait starts
// over) or stopped. Nothing of ours runs meanwhile: no thread, no polling.
//
// The owner says in its call whether the thing is still idle (it may have been used again
// since): the timer only says when to look. stop() before the owner's state goes, and
// before the process ends - a call must not come while the system's threads are being
// torn down (graphics drivers wait for theirs then, forever).
#pragma once

#include <chrono>
#include <functional>

#include "core/attributes.h"
#include "core/sync.h"

namespace foc {

class LetGoTimer {
 public:
  explicit LetGoTimer(std::function<void()> on_time FOC_LIFETIMEBOUND);
  ~LetGoTimer();
  LetGoTimer(const LetGoTimer&) = delete;
  LetGoTimer& operator=(const LetGoTimer&) = delete;
  LetGoTimer(LetGoTimer&&) = delete;
  LetGoTimer& operator=(LetGoTimer&&) = delete;

  // Calls once after `wait` from now (give or take a second: the system may serve it with
  // other timers due then). Armed again, the wait starts over. Nothing after stop().
  void arm(std::chrono::milliseconds wait) noexcept FOC_EXCLUDES(mutex_);
  // No call until armed again (one already running finishes).
  void cancel() noexcept FOC_EXCLUDES(mutex_);
  // No call any more, and none running when this returns.
  void stop() noexcept FOC_EXCLUDES(mutex_);

  // (The system's call comes here, with the timer as `context`.)
  static void fire(void* context) noexcept;

 private:
  std::function<void()> on_time_;
  Mutex mutex_;
  void* timer_ FOC_GUARDED_BY(mutex_) =
      nullptr;  // the system's (a PTP_TIMER: windows.h is not included here)
};

}  // namespace foc
