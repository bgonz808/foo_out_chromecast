// The rules of a stall, as plain reckoning (so that they can be tested without a device):
// what the device's reports say once they are set against what it has been sent.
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
#include <cstdint>
#include <optional>

namespace foc::stall_rules {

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
