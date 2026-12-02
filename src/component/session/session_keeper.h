// Keeps the device's session when its output goes. foobar2000 ends an output the moment
// playback stops, and the session went with it: the receiver application was stopped
// and the connection closed - so a stop and a start again waited for the device to
// launch the receiver anew, 1.6 to 2.1 s of every start (measured on a Chromecast Ultra,
// 2026-12-01; the connection itself is 30 to 50 ms, and asking a device to launch an
// application it is already running takes as long as a launch). Here the session
// outlives its output for as long as delays.h says (Delay::SessionAfterOutput; none: it
// closes with the output, as it always did), and the next output to the same device
// takes it back: its first stream is loaded at once.
//
// While it is kept the device shows the receiver's idle screen, and the session's
// thread wakes for its heartbeat (every 5 s). Nothing runs here: a kept session closes
// itself when its time is up - or the device ends it: another sender's application, the
// receiver's own idle timeout, the network - and then asks for sweep().
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

#include "core/attributes.h"
#include "core/cast_session.h"
#include "core/sync.h"

namespace foc {

class SessionKeeper {
 public:
  // What a session was made for: another device, or other options, needs another.
  struct Key {
    std::string host;
    std::string app_id;
    std::uint32_t poll_seconds = 0;
    std::uint16_t port = 0;
    bool stop_app_on_close = true;

    [[nodiscard]] bool operator==(const Key&) const = default;
  };

  static SessionKeeper& instance();

  // The kept session if it is `key`'s and still ready; none otherwise (and one that is
  // another's is closed).
  [[nodiscard]] std::unique_ptr<CastSession> take(const Key& key) FOC_EXCLUDES(mutex_);
  // An output that closes hands its session over. Kept if the wait says so and it is
  // ready; closed here otherwise, as the output would have.
  void keep(std::unique_ptr<CastSession> session, Key key) noexcept FOC_EXCLUDES(mutex_);
  // Whatever is kept closes now (foobar2000 is closing).
  void let_go() noexcept FOC_EXCLUDES(mutex_);
  // A kept session that has closed itself is dropped.
  void sweep() noexcept FOC_EXCLUDES(mutex_);
  // The wait was changed on the page: the kept session's time is reckoned again.
  void delays_changed() noexcept FOC_EXCLUDES(mutex_);

 private:
  SessionKeeper() = default;

  Mutex mutex_;
  std::unique_ptr<CastSession> kept_ FOC_GUARDED_BY(mutex_);
  Key key_ FOC_GUARDED_BY(mutex_);
  std::chrono::steady_clock::time_point since_ FOC_GUARDED_BY(mutex_);
};

}  // namespace foc
