#include "own_threads.h"

#include <Windows.h>

#include <algorithm>
#include <cstdint>
#include <vector>

#include "core/sync.h"

namespace foc::own_threads {
namespace {

std::uint64_t ticks(const FILETIME& time) noexcept {
  constexpr unsigned kHighShift = 32;
  return (static_cast<std::uint64_t>(time.dwHighDateTime) << kHighShift) | time.dwLowDateTime;
}

// Kernel and user time of a thread so far, in 100 ns.
std::uint64_t used(HANDLE thread) noexcept {
  FILETIME created{};
  FILETIME exited{};
  FILETIME kernel{};
  FILETIME user{};
  if (GetThreadTimes(thread, &created, &exited, &kernel, &user) == 0) {
    return 0;
  }
  return ticks(kernel) + ticks(user);
}

class Registry {
 public:
  static Registry& instance() {
    static Registry registry;
    return registry;
  }

  void add(HANDLE thread) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    live_.push_back(thread);
  }

  // The thread has ended (or is ending): its time is kept, its handle closed.
  void remove(HANDLE thread) noexcept FOC_EXCLUDES(mutex_) {
    const std::uint64_t spent = used(thread);
    {
      const MutexLock lock(mutex_);
      std::erase(live_, thread);
      ended_ += spent;
    }
    CloseHandle(thread);
  }

  [[nodiscard]] Figures figures() const noexcept FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    Figures now{.ticks = ended_, .threads = static_cast<std::uint32_t>(live_.size())};
    for (HANDLE thread : live_) {
      now.ticks += used(thread);
    }
    return now;
  }

 private:
  Registry() = default;

  mutable Mutex mutex_;
  std::vector<HANDLE> live_ FOC_GUARDED_BY(mutex_);
  std::uint64_t ended_ FOC_GUARDED_BY(mutex_) = 0;
};

// One a registered thread: as the thread ends (its thread-local objects are destroyed),
// it is taken out of the registry.
class Registration {
 public:
  Registration() = default;
  ~Registration() {
    if (handle_ != nullptr) {
      Registry::instance().remove(handle_);
    }
  }
  Registration(const Registration&) = delete;
  Registration& operator=(const Registration&) = delete;
  Registration(Registration&&) = delete;
  Registration& operator=(Registration&&) = delete;

  void take(HANDLE handle) noexcept { handle_ = handle; }
  [[nodiscard]] bool taken() const noexcept { return handle_ != nullptr; }

 private:
  HANDLE handle_ = nullptr;
};

}  // namespace

void register_this_thread() noexcept {
  try {
    thread_local Registration registration;
    if (registration.taken()) {
      return;  // (named twice)
    }
    HANDLE handle = nullptr;
    // A handle of its own to the thread (the pseudo handle means "whoever asks").
    if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &handle,
                        THREAD_QUERY_LIMITED_INFORMATION, FALSE, 0) == 0) {
      return;
    }
    Registry::instance().add(handle);
    registration.take(handle);
    // NOLINTNEXTLINE(bugprone-empty-catch): no memory to register it: not counted, nothing else changes
  } catch (...) {
  }
}

Figures figures() noexcept {
  try {
    return Registry::instance().figures();
  } catch (...) {
    return {};
  }
}

}  // namespace foc::own_threads
