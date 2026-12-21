// A counter that runs with a real one - or stands where it is stepped to. What a
// hosted visualizer is told its high-resolution counter reads when its frames are made
// on demand: time stands at the frame being drawn and moves only when the next frame
// is asked for, faster or slower than real time. It never goes back, and it never
// jumps when it is set running again: it runs on from where it stands.
//
// Readers (any thread, any number) take no lock; steps are made one at a time.
#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>

#include "core/attributes.h"
#include "core/sync.h"

namespace foc::video {

class SteppedCounter {
 public:
  // Never stepped: the counter is the real one.
  [[nodiscard]] bool real() const noexcept {
    return !stepped_.load(std::memory_order_relaxed) && ahead_.load(std::memory_order_relaxed) == 0;
  }
  [[nodiscard]] bool stepped() const noexcept { return stepped_.load(std::memory_order_relaxed); }
  // What the counter reads when the real one reads `real_now`. (Read where it stands at the
  // next frame's time: it has been seen there - let_pass.)
  [[nodiscard]] std::int64_t at(std::int64_t real_now) const noexcept {
    if (!stepped_.load(std::memory_order_relaxed)) {
      return real_now + ahead_.load(std::memory_order_relaxed);
    }
    if (at_limit_.load(std::memory_order_relaxed)) {
      seen_at_limit_.store(true, std::memory_order_relaxed);
    }
    return stands_.load(std::memory_order_relaxed);
  }

  // The counter stands at the time `seconds` (of whatever is being drawn: a stream)
  // until it is stepped again; `per_second` counts make a second. The first step
  // leaves it where it is - that is where `seconds` is from then on - and a step to an
  // earlier time (a new stream) leaves it where it is likewise. `frame` counts on is the
  // next frame's time: let_pass() goes no further.
  void step(double seconds, std::int64_t real_now, std::int64_t per_second, std::int64_t frame = 0)
      FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    at_limit_.store(false);
    seen_at_limit_.store(false);
    if (!stepped_.load()) {
      from_ticks_ = real_now + ahead_.load();
      from_seconds_ = seconds;
      stands_.store(from_ticks_);
      limit_ = from_ticks_ + frame;
      stepped_.store(true);
      return;
    }
    const std::int64_t stands = stands_.load();
    const std::int64_t wanted =
        from_ticks_ + std::llround((seconds - from_seconds_) * static_cast<double>(per_second));
    if (wanted < stands) {
      from_ticks_ = stands;
      from_seconds_ = seconds;
      limit_ = stands + frame;
      return;
    }
    stands_.store(wanted);
    limit_ = wanted + frame;
  }

  // Stepped: `ticks` of its time pass while it stands, but never past the next frame's
  // time (step's `frame`). The next step takes it on from there as ever: what was let
  // pass is part of that step, not added to it. True if it waits in vain: it was read at
  // the next frame's time and pauses still - what it waits for comes after that frame, and
  // no more passes until the next step. (Only so: one that does not read the counter is
  // not waiting for it.)
  bool let_pass(std::int64_t ticks) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    const std::int64_t stands = stands_.load();
    if (!stepped_.load()) {
      return false;
    }
    if (ticks > 0 && stands < limit_) {
      stands_.store(std::min(stands + ticks, limit_));
    }
    const bool at_limit = stands_.load() >= limit_;
    const bool in_vain = at_limit && at_limit_.load() && seen_at_limit_.load();
    at_limit_.store(at_limit);
    return in_vain;
  }

  // The counter runs again, with the real one, from where it stands.
  void run(std::int64_t real_now) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    if (!stepped_.load()) {
      return;
    }
    ahead_.store(stands_.load() - real_now);
    stepped_.store(false);
  }

 private:
  std::atomic<bool> stepped_{false};
  std::atomic<std::int64_t> ahead_{0};                  // running: this far ahead of the real counter
  std::atomic<std::int64_t> stands_{0};                 // stepped: where it stands
  std::atomic<bool> at_limit_{false};                   // stepped: it stands at the next frame's time
  mutable std::atomic<bool> seen_at_limit_{false};      // and has been read there since the step
  Mutex mutex_;                                         // one step at a time
  double from_seconds_ FOC_GUARDED_BY(mutex_) = 0.0;    // the time the steps count from
  std::int64_t from_ticks_ FOC_GUARDED_BY(mutex_) = 0;  // and where the counter stood then
  std::int64_t limit_ FOC_GUARDED_BY(mutex_) = 0;       // the next frame's time: let_pass() stops there
};

}  // namespace foc::video
