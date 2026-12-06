// Mutex / condition-variable wrappers carrying Clang Thread Safety Analysis
// annotations, so that -Wthread-safety can prove at compile time that guarded state
// is only touched with its lock held. The MSVC STL's std::mutex is not annotated,
// hence the thin wrappers.
#pragma once

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>

#include "core/text/fixed_text.h"

// NOLINTBEGIN(cppcoreguidelines-macro-usage): attributes cannot be spelled any other way.
#ifdef __clang__
#define FOC_TSA(x) __attribute__((x))
#else
#define FOC_TSA(x)
#endif

#define FOC_CAPABILITY(x) FOC_TSA(capability(x))
#define FOC_SCOPED_CAPABILITY FOC_TSA(scoped_lockable)
#define FOC_GUARDED_BY(x) FOC_TSA(guarded_by(x))
#define FOC_PT_GUARDED_BY(x) FOC_TSA(pt_guarded_by(x))
#define FOC_REQUIRES(...) FOC_TSA(requires_capability(__VA_ARGS__))
#define FOC_EXCLUDES(...) FOC_TSA(locks_excluded(__VA_ARGS__))
#define FOC_ACQUIRE(...) FOC_TSA(acquire_capability(__VA_ARGS__))
#define FOC_RELEASE(...) FOC_TSA(release_capability(__VA_ARGS__))
#define FOC_NO_THREAD_SAFETY_ANALYSIS FOC_TSA(no_thread_safety_analysis)
// NOLINTEND(cppcoreguidelines-macro-usage)

namespace foc {

class CondVar;

// How often a thread found a lock of ours held by another and had to wait, and for how
// long, since the process started: whether our threads - and a visualizer's, where it
// runs our hooks - keep each other from working. (A lock that is free costs what it
// did; only a wait is timed.)
// Waits are also counted by length: up to each of these (microseconds; the last is a
// frame at 60 a second), and longer.
inline constexpr std::array<std::uint32_t, 5> kLockWaitLimitsUs{50, 200, 1000, 5000, 16667};
struct LockWaits {
  std::uint64_t times = 0;
  std::uint64_t total_us = 0;
  std::uint32_t longest_us = 0;
  std::array<std::uint64_t, kLockWaitLimitsUs.size() + 1> by_length{};
};
[[nodiscard]] LockWaits lock_waits() noexcept;
// The same in words: "12 times, 1.3 ms in all, longest 0.41 ms; to 50 us: 9, to 200 us: 2, ...".
[[nodiscard]] Line lock_waits_text();

namespace detail {
void lock_waited(std::chrono::steady_clock::duration time) noexcept;
}  // namespace detail

class FOC_CAPABILITY("mutex") Mutex {
 public:
  Mutex() = default;
  ~Mutex() = default;
  Mutex(const Mutex&) = delete;
  Mutex& operator=(const Mutex&) = delete;
  Mutex(Mutex&&) = delete;
  Mutex& operator=(Mutex&&) = delete;

  void lock() FOC_ACQUIRE() { impl_.lock(); }
  void unlock() FOC_RELEASE() { impl_.unlock(); }

 private:
  friend class MutexLock;
  std::mutex impl_;
};

// Scoped lock. Also the handle a CondVar waits on.
class FOC_SCOPED_CAPABILITY MutexLock {
 public:
  explicit MutexLock(Mutex& mutex) FOC_ACQUIRE(mutex) : lock_(mutex.impl_, std::try_to_lock) {
    if (!lock_.owns_lock()) {
      // Held by another thread: waited for, and the wait counted (lock_waits()).
      // (The mutex itself is locked and then adopted: unique_lock's own lock() checks
      // and may throw, which a destructor that locks must not.)
      const std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
      mutex.impl_.lock();
      lock_ = std::unique_lock<std::mutex>(mutex.impl_, std::adopt_lock);
      detail::lock_waited(std::chrono::steady_clock::now() - began);
    }
  }
  ~MutexLock() FOC_RELEASE() = default;
  MutexLock(const MutexLock&) = delete;
  MutexLock& operator=(const MutexLock&) = delete;
  MutexLock(MutexLock&&) = delete;
  MutexLock& operator=(MutexLock&&) = delete;

 private:
  friend class CondVar;
  std::unique_lock<std::mutex> lock_;
};

// Condition variable. Callers loop on their predicate explicitly
// (`while (!ready) cv.wait(lock);`) so the analysis sees every guarded read.
class CondVar {
 public:
  void wait(MutexLock& lock) { impl_.wait(lock.lock_); }

  // Returns false if the timeout elapsed.
  template <typename Rep, typename Period>
  bool wait_for(MutexLock& lock, std::chrono::duration<Rep, Period> timeout) {
    return impl_.wait_for(lock.lock_, timeout) == std::cv_status::no_timeout;
  }

  // Returns false if the deadline passed.
  template <typename Clock, typename Duration>
  bool wait_until(MutexLock& lock, std::chrono::time_point<Clock, Duration> deadline) {
    return impl_.wait_until(lock.lock_, deadline) == std::cv_status::no_timeout;
  }

  void notify_one() noexcept { impl_.notify_one(); }
  void notify_all() noexcept { impl_.notify_all(); }

 private:
  std::condition_variable impl_;
};

}  // namespace foc
