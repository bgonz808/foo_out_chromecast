// The rules of a stall, as plain reckoning (so that they can be tested without a device):
// what the device's reports say once they are set against what it has been sent.
//
// placed - where a device that last said it was playing is now. Its last report, carried
//   on in real time; but never past the end of what it was sent: run past that, it ran dry
//   somewhere after its last report and has stood there since (a device plays only what it
//   holds). Its last report it is then, until the next one comes - not the end of what it
//   was sent, which moves on with every send: taken as its place, the picture's frames
//   due from there on were given up as too late while the device waited for them (259 of
//   them, 4.3 s of picture held, after this computer held still 9 s with a Chromecast Ultra
//   playing, 2026-12-20; with this, 40 instead of 138 on the mock TV). Not enough alone where
//   the link is down after this computer held still: there the sends rush past the carried
//   report before a new one comes (still 204-244 on the Ultra).
//
// StuckWatch - a device that goes on buffering after it has been sent enough to go on is not
//   coming back by itself. A Chromecast stops trying after a minute of buffering (Chromium's media
//   pipeline: no "buffering ended" after 60 s); seen on a Chromecast Ultra (2026-12-20):
//   this computer held still 70 s, and the device stood at 13.7 s, buffering, for all of the
//   131 s it was watched - 50 s more of the stream sent to it once this computer went on.
//   After a shorter stall it went on 0.3-0.4 s after its sound came back.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace foc::stall_rules {

// Seconds: its last report (`reported`), that carried on to now (`carried`, the same while
// it does not play) and the end of what it has been sent (`sent`).
[[nodiscard]] constexpr double placed(double reported, double carried, double sent) noexcept {
  return carried > sent ? std::min(reported, sent) : carried;
}

// What is enough to go on: a second of each track for the device's player, two more for
// what reads the stream ahead of it - sent to it since it stopped (by the sound sent; the
// picture goes with its sound, a fragment at a time). Counted from its stop, not from its
// position: what the network's buffers hold while it is cut off counts as sent but never
// arrived (a mock TV that stopped reading, its stall taken for stuck 12 s in).
inline constexpr std::uint64_t kSentEnoughMs = 3000;
// Buffering on so long after that: it is stuck.
inline constexpr std::chrono::seconds kStuckAfter{10};
// And another try at the soonest this long after one (a device the try did not bring back
// is not tried every few seconds).
inline constexpr std::chrono::seconds kNextTryAfter{60};

// A stream the device had read and then lost - its load failed, or it stopped with an error, and
// loading it again did not bring it back - is given anew from where it was: up to kMostNewStreams
// times within kNextTryAfter of the first (three tries in all, as for a start the device turns
// down). `given`: new streams given since that first; `since_first`: how long ago it was.
inline constexpr std::size_t kMostNewStreams = 2;
[[nodiscard]] constexpr bool worth_a_new_stream(std::size_t given,
                                                std::chrono::steady_clock::duration since_first) noexcept {
  return given < kMostNewStreams || since_first >= kNextTryAfter;
}

// A device's stops to buffer while it plays, counted where its word arrives (CastSession, each
// status it sends) rather than where the output looks (foobar2000's updates): one that comes and
// goes between two looks is still told. Measured 2026-12-25, a mock TV reading 11 Mbit/s of a
// 2160p stream: 15 stalls of at most 0.7 s, none told. Past a stream's first second only, as the
// output's own look (a start's stop is the start's: watch_start). Per load: a new one starts at
// none. The count stays at its most once there.
struct Stalls {
  using Clock = std::chrono::steady_clock;
  Clock::time_point began;  // the last one's
  Clock::time_point ended;  // the last one's end: the epoch while it lasts
  double position = 0.0;    // where it stopped, in seconds
  std::uint16_t count = 0;
};
inline constexpr double kStallsPastSeconds = 1.0;

// The device's word: it played before (`was_playing`) and buffers now - a stall begins; it plays
// or is paused now (`going_on`) - the one before has ended.
[[nodiscard]] constexpr Stalls noted(Stalls stalls, bool was_playing, bool buffering, bool going_on,
                                     double position, Stalls::Clock::time_point now) noexcept {
  constexpr std::uint16_t kMost = 0xFFFF;
  if (was_playing && buffering && position > kStallsPastSeconds) {
    stalls.count = stalls.count == kMost ? kMost : static_cast<std::uint16_t>(stalls.count + 1);
    stalls.began = now;
    stalls.ended = {};
    stalls.position = position;
  } else if (going_on && stalls.count != 0 && stalls.ended == Stalls::Clock::time_point{}) {
    stalls.ended = now;
  }
  return stalls;
}

// What the output has not told of a load's stalls, `told` of them so far: the last one, once it is
// over, and how many there were since (`missed`, it included; the ones before it are known only by
// number). None while one lasts: the output's own look may yet see it.
struct Untold {
  std::chrono::milliseconds lasted{0};
  double position = 0.0;
  std::uint16_t missed = 0;
};
[[nodiscard]] constexpr std::optional<Untold> untold(const Stalls& stalls, std::uint16_t told) noexcept {
  if (stalls.count <= told || stalls.ended == Stalls::Clock::time_point{}) {
    return std::nullopt;
  }
  return Untold{.lasted = std::chrono::duration_cast<std::chrono::milliseconds>(stalls.ended - stalls.began),
                .position = stalls.position,
                .missed = static_cast<std::uint16_t>(stalls.count - told)};
}

// Watches one device's stalls. look() is asked whenever its status is looked at.
class StuckWatch {
 public:
  using Clock = std::chrono::steady_clock;

  // `buffering`: the device says it buffers, after it had played; `stream`: which of ours it
  // plays; `sent_ms`: how much of that stream it has been sent, in ms of its sound. True once
  // when it is stuck: then load it again from where it stands.
  [[nodiscard]] bool look(Clock::time_point now, bool buffering, std::uint64_t stream,
                          std::uint64_t sent_ms) noexcept {
    if (!buffering || (stall_ && stall_->stream != stream)) {
      stall_.reset();
    }
    if (!buffering) {
      return false;
    }
    if (!stall_) {
      stall_ = Stall{.stream = stream, .sent_from_ms = sent_ms, .enough_since = std::nullopt};
      return false;
    }
    if (!stall_->enough_since) {
      if (sent_ms >= stall_->sent_from_ms + kSentEnoughMs) {
        stall_->enough_since = now;
      }
      return false;
    }
    if (now - *stall_->enough_since < kStuckAfter || (tried_at_ && now - *tried_at_ < kNextTryAfter)) {
      return false;
    }
    tried_at_ = now;
    stall_.reset();
    return true;
  }

 private:
  struct Stall {
    std::uint64_t stream = 0;
    std::uint64_t sent_from_ms = 0;                 // sent when it was first seen stopped
    std::optional<Clock::time_point> enough_since;  // sent enough more since then
  };
  std::optional<Stall> stall_;
  std::optional<Clock::time_point> tried_at_;
};

}  // namespace foc::stall_rules
