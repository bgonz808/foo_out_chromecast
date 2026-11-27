// Mutex / condition-variable wrappers carrying Clang Thread Safety Analysis
// annotations, so that -Wthread-safety can prove at compile time that guarded state
// is only touched with its lock held. The MSVC STL's std::mutex is not annotated,
// hence the thin wrappers.
#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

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
  explicit MutexLock(Mutex& mutex) FOC_ACQUIRE(mutex) : lock_(mutex.impl_) {}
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
