#include "session_keeper.h"

#include <SDK/foobar2000.h>

#include <chrono>
#include <memory>
#include <utility>

#include "core/cast_session.h"
#include "core/sync.h"
#include "core/timing/delays.h"

namespace foc {
namespace {

// On the session's own thread, as it ends: only a request to the main thread.
void closed_while_kept() {
  fb2k::inMainThread([] { SessionKeeper::instance().sweep(); });
}

}  // namespace

SessionKeeper& SessionKeeper::instance() {
  static SessionKeeper keeper;
  return keeper;
}

std::unique_ptr<CastSession> SessionKeeper::take(const Key& key) {
  std::unique_ptr<CastSession> kept;
  bool fits = false;
  {
    const MutexLock lock(mutex_);
    kept = std::move(kept_);
    fits = kept != nullptr && key_ == key;
  }
  if (kept == nullptr || !fits || !kept->take_back()) {
    return nullptr;  // (another's, or one that closed meanwhile, ends here, outside the lock)
  }
  return kept;
}

void SessionKeeper::keep(std::unique_ptr<CastSession> session, Key key) noexcept {
  if (session == nullptr) {
    return;
  }
  const std::chrono::milliseconds wait = delays::get(delays::Delay::SessionAfterOutput);
  if (wait <= std::chrono::milliseconds(0) || core_api::is_shutting_down()) {
    return;  // it closes with its output
  }
  const auto now = std::chrono::steady_clock::now();
  try {
    if (!session->keep_until(now + wait, &closed_while_kept)) {
      return;  // not ready: of no use to the next output
    }
  } catch (...) {
    return;
  }
  std::unique_ptr<CastSession> before;
  {
    const MutexLock lock(mutex_);
    before = std::exchange(kept_, std::move(session));
    key_ = std::move(key);
    since_ = now;
  }
}

void SessionKeeper::let_go() noexcept {
  std::unique_ptr<CastSession> kept;
  {
    const MutexLock lock(mutex_);
    kept = std::move(kept_);
  }
}

void SessionKeeper::sweep() noexcept {
  std::unique_ptr<CastSession> closed;
  {
    const MutexLock lock(mutex_);
    if (kept_ != nullptr && kept_->closed()) {
      closed = std::move(kept_);
    }
  }
}

void SessionKeeper::delays_changed() noexcept {
  const MutexLock lock(mutex_);
  if (kept_ == nullptr) {
    return;
  }
  try {
    // From when it was kept, not from now: the page's value is the whole wait.
    (void)kept_->keep_until(since_ + delays::get(delays::Delay::SessionAfterOutput), nullptr);
  } catch (...) {  // NOLINT(bugprone-empty-catch): it keeps the time it had
  }
}

}  // namespace foc
