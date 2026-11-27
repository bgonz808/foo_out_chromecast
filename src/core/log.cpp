#include "log.h"

#include <atomic>
#include <memory>

#include "sync.h"

namespace foc {
namespace {

struct LogState {
  Mutex mutex;
  // Shared so a sink being replaced stays alive for calls already in flight.
  std::shared_ptr<const LogSink> sink FOC_GUARDED_BY(mutex);
  std::atomic<LogLevel> minimum{LogLevel::Info};
};

LogState& state() {
  // Leaked on purpose: worker threads may log during static destruction.
  static auto* const instance = new LogState();  // NOLINT(cppcoreguidelines-owning-memory)
  return *instance;
}

}  // namespace

void set_log_sink(LogSink sink) {
  auto shared = sink ? std::make_shared<const LogSink>(std::move(sink)) : nullptr;
  LogState& log_state = state();
  const MutexLock lock(log_state.mutex);
  log_state.sink = std::move(shared);
}

void set_log_level(LogLevel minimum) {
  state().minimum.store(minimum, std::memory_order_relaxed);
}

bool log_enabled(LogLevel level) noexcept {
  return level >= state().minimum.load(std::memory_order_relaxed);
}

void log_message(LogLevel level, std::string_view message) {
  if (!log_enabled(level)) {
    return;
  }
  std::shared_ptr<const LogSink> sink;
  {
    LogState& log_state = state();
    const MutexLock lock(log_state.mutex);
    sink = log_state.sink;
  }
  if (sink) {
    (*sink)(level, message);
  }
}

}  // namespace foc
