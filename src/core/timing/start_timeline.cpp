#include "start_timeline.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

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

  void loaded(bool queued) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    queued_ = queued;
    load_ = Clock::now();
    if (loads_++ == 0) {
      first_load_ = load_;
    }
    started_ = true;
    stalled_now_ = false;
    notes_.clear();
    reached_.fill(-1);
    playing_position_ = -1;
    stalls_ = 0;
    last_stall_ = -1;
  }

  void reached(Stage stage, std::int32_t position_ms) FOC_EXCLUDES(mutex_) {
    Snapshot done;
    bool again = false;
    {
      const MutexLock lock(mutex_);
      std::int32_t& at = reached_.at(static_cast<std::size_t>(stage));
      const auto now = static_cast<std::int32_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - load_).count());
      if (started_ && stage == Stage::Playing && stalled_now_) {
        // Playing again after a stall: said once, with when.
        stalled_now_ = false;
        again = true;
        done = taken(now);
      } else {
        if (!started_ || at >= 0) {
          return;
        }
        at = now;
        if (stage != Stage::Playing) {
          return;
        }
        playing_position_ = position_ms;
        done = taken(-1);
      }
    }
    if (!again && done.queued) {
      log(LogLevel::Info,
          "start: queued behind the stream from before the restart; after queuing: request {} ms, header {} "
          "ms, sound {} ms, picture {} ms, playing {} ms",
          done.ms.at(0), done.ms.at(1), done.ms.at(2), done.ms.at(3), done.ms.at(5));
    } else if (!again) {
      const std::string into = done.playing_position_ms >= 0
                                   ? std::format(", {} ms into the stream", done.playing_position_ms)
                                   : "";
      log(LogLevel::Info,
          "start: request {} ms, header {} ms, sound {} ms, picture {} ms, drawn {} ms, playing reported {} "
          "ms "
          "after LOAD{}",
          done.ms.at(0), done.ms.at(1), done.ms.at(2), done.ms.at(3), done.ms.at(4), done.ms.at(5), into);
    }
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
      stalled_now_ = true;
      last_stall_ = static_cast<std::int32_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - load_).count());
      now = taken(-1);
    }
    log(LogLevel::Warning, "the device stopped to wait for data, {} ms after LOAD ({} so far)",
        now.last_stall, now.stalls);
    if (const Listener listener = listener_.load(); listener != nullptr) {
      listener(now);
    }
  }

  [[nodiscard]] bool noting() FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return started_ && notes_.size() < kNotes && Clock::now() - load_ < std::chrono::seconds(kNoteSeconds);
  }

  void note(std::string text) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    const auto since = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - load_);
    if (!started_ || notes_.size() >= kNotes || since >= std::chrono::seconds(kNoteSeconds)) {
      return;
    }
    notes_.push_back(Note{.ms = static_cast<std::int32_t>(since.count()), .text = std::move(text)});
  }

  [[nodiscard]] std::vector<Note> notes() FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return notes_;
  }

  [[nodiscard]] Snapshot snapshot() FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return taken(-1);
  }

 private:
  [[nodiscard]] Snapshot taken(std::int32_t resumed) const FOC_REQUIRES(mutex_) {
    return Snapshot{.started = started_,
                    .queued = queued_,
                    .ms = reached_,
                    .stalls = stalls_,
                    .last_stall = last_stall_,
                    .resumed = resumed,
                    .playing_position_ms = playing_position_,
                    .loads = loads_,
                    .first_load_before_ms = static_cast<std::int32_t>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(load_ - first_load_).count())};
  }

  std::atomic<Listener> listener_{nullptr};
  Mutex mutex_;
  Clock::time_point load_ FOC_GUARDED_BY(mutex_);
  bool started_ FOC_GUARDED_BY(mutex_) = false;
  bool queued_ FOC_GUARDED_BY(mutex_) = false;
  std::uint32_t stalls_ FOC_GUARDED_BY(mutex_) = 0;
  bool stalled_now_ FOC_GUARDED_BY(mutex_) = false;  // the device waits for data since the last stall
  std::int32_t last_stall_ FOC_GUARDED_BY(mutex_) = -1;
  std::int32_t playing_position_ FOC_GUARDED_BY(mutex_) = -1;
  std::uint32_t loads_ FOC_GUARDED_BY(mutex_) = 0;  // in this run, never reset
  Clock::time_point first_load_ FOC_GUARDED_BY(mutex_);
  std::array<std::int32_t, kStages> reached_ FOC_GUARDED_BY(mutex_){-1, -1, -1, -1, -1, -1};
  std::vector<Note> notes_ FOC_GUARDED_BY(mutex_);
};

}  // namespace

void loaded() noexcept {
  try {
    Timeline::instance().loaded(false);
  } catch (...) {  // NOLINT(bugprone-empty-catch): figures only; never at the cost of a cast
  }
}

void queued() noexcept {
  try {
    Timeline::instance().loaded(true);
  } catch (...) {  // NOLINT(bugprone-empty-catch): figures only; never at the cost of a cast
  }
}

void reached(Stage stage) noexcept {
  try {
    Timeline::instance().reached(stage, -1);
  } catch (...) {  // NOLINT(bugprone-empty-catch): figures only; never at the cost of a cast
  }
}

void playing(std::optional<double> position_seconds) noexcept {
  constexpr double kMsPerSecond = 1000.0;
  constexpr double kLongest = 86'400'000.0;  // a day: kept in an int32
  try {
    const std::int32_t position_ms =
        position_seconds && *position_seconds >= 0.0
            ? static_cast<std::int32_t>(std::lround(std::min(*position_seconds * kMsPerSecond, kLongest)))
            : -1;
    Timeline::instance().reached(Stage::Playing, position_ms);
  } catch (...) {  // NOLINT(bugprone-empty-catch): figures only; never at the cost of a cast
  }
}

void stalled() noexcept {
  try {
    Timeline::instance().stalled();
  } catch (...) {  // NOLINT(bugprone-empty-catch): figures only; never at the cost of a cast
  }
}

bool noting() noexcept {
  try {
    return Timeline::instance().noting();
  } catch (...) {
    return false;
  }
}

void note(std::string text) noexcept {
  try {
    Timeline::instance().note(std::move(text));
  } catch (...) {  // NOLINT(bugprone-empty-catch): figures only
  }
}

std::vector<Note> notes() noexcept {
  try {
    return Timeline::instance().notes();
  } catch (...) {
    return {};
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
