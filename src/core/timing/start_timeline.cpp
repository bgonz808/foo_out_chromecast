#include "start_timeline.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>

#include "core/log.h"
#include "core/sync.h"

namespace foc::start_timeline {
namespace {

using Clock = std::chrono::steady_clock;

class Timeline {
 public:
  static Timeline& instance() {
    static Timeline timeline;
    return timeline;
  }

  void loaded() FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    load_ = Clock::now();
    started_ = true;
    reached_.fill(-1);
    stalls_ = 0;
    last_stall_ = -1;
  }

  void reached(Stage stage) FOC_EXCLUDES(mutex_) {
    Snapshot done;
    {
      const MutexLock lock(mutex_);
      std::int32_t& at = reached_.at(static_cast<std::size_t>(stage));
      if (!started_ || at >= 0) {
        return;
      }
      at = static_cast<std::int32_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - load_).count());
      if (stage != Stage::Playing) {
        return;
      }
      done = Snapshot{.started = true, .ms = reached_, .stalls = stalls_, .last_stall = last_stall_};
    }
    log(LogLevel::Info,
        "start: request {} ms, header {} ms, sound {} ms, picture {} ms, drawn {} ms, playing {} ms after "
        "LOAD",
        done.ms.at(0), done.ms.at(1), done.ms.at(2), done.ms.at(3), done.ms.at(4), done.ms.at(5));
    if (const Listener listener = listener_.load(); listener != nullptr) {
      listener(done);
    }
  }

  void set_listener(Listener listener) noexcept { listener_.store(listener); }

  void stalled() FOC_EXCLUDES(mutex_) {
    Snapshot now;
    {
      const MutexLock lock(mutex_);
      if (!started_ || reached_.at(static_cast<std::size_t>(Stage::Playing)) < 0) {
        return;
      }
      ++stalls_;
      last_stall_ = static_cast<std::int32_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - load_).count());
      now = Snapshot{.started = true, .ms = reached_, .stalls = stalls_, .last_stall = last_stall_};
    }
    log(LogLevel::Warning, "the device stopped to wait for data, {} ms after LOAD ({} so far)",
        now.last_stall, now.stalls);
    if (const Listener listener = listener_.load(); listener != nullptr) {
      listener(now);
    }
  }

  [[nodiscard]] Snapshot snapshot() FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return Snapshot{.started = started_, .ms = reached_, .stalls = stalls_, .last_stall = last_stall_};
  }

 private:
  std::atomic<Listener> listener_{nullptr};
  Mutex mutex_;
  Clock::time_point load_ FOC_GUARDED_BY(mutex_);
  bool started_ FOC_GUARDED_BY(mutex_) = false;
  std::uint32_t stalls_ FOC_GUARDED_BY(mutex_) = 0;
  std::int32_t last_stall_ FOC_GUARDED_BY(mutex_) = -1;
  std::array<std::int32_t, kStages> reached_ FOC_GUARDED_BY(mutex_){-1, -1, -1, -1, -1, -1};
};

}  // namespace

void loaded() noexcept {
  try {
    Timeline::instance().loaded();
  } catch (...) {  // NOLINT(bugprone-empty-catch): figures only; never at the cost of a cast
  }
}

void reached(Stage stage) noexcept {
  try {
    Timeline::instance().reached(stage);
  } catch (...) {  // NOLINT(bugprone-empty-catch): figures only; never at the cost of a cast
  }
}

void stalled() noexcept {
  try {
    Timeline::instance().stalled();
  } catch (...) {  // NOLINT(bugprone-empty-catch): figures only; never at the cost of a cast
  }
}

void set_listener(Listener listener) noexcept {
  try {
    Timeline::instance().set_listener(listener);
  } catch (...) {  // NOLINT(bugprone-empty-catch): figures only
  }
}

Snapshot snapshot() noexcept {
  try {
    return Timeline::instance().snapshot();
  } catch (...) {
    return {};
  }
}

}  // namespace foc::start_timeline
