// The link's share of the stride (stride_steps.h is the encoder's): when the link carries less than
// the stream, the device runs dry - and the sound shares the stream, so the sound stops too. Measured
// 2026-12-25 on a mock TV reading ~6.4 Mbit/s of a ~9.5 Mbit/s 1080p stream: 14 stalls, 7.8 s of 30
// silent, nothing gave way. Fewer new pictures make the stream lighter even at a constant bitrate
// (2160p HEVC at 15 Mbit/s with 1 new picture in 3-4 read 5-6 Mbit/s, and did not stall under a cap
// that stalled it at every one), so the picture gives way and the sound goes on. (The encoder's own
// bitrate cannot move while it runs: Intel's takes the setting and ignores it.)
//
// What the link carries is measured against what the stream needs, both in bytes: the bytes the
// device acknowledged a second of the clock, against the bytes a second of the stream took as sent
// (whatever the link's pace, a second of the stream weighs what it weighs). Their ratio is the share
// of real time the link delivers. (A first try went by how much picture the device had left and how
// much waited here: on demand, nothing waits here - the picture is made ~1.4 s ahead of the device's
// need, which slows with it - and the device's lead, counted in whole sends from its late reports,
// read 1-2 s high. It never moved.) Over the last kWindow seconds, while the device plays:
//  - Ours: TCP had nothing of ours to send kOursPercent of the time - the hold-up is this side's (the
//    encoder behind is stride_steps.h's to answer; a stream made at its own pace leaves gaps too), so
//    the link has room, whatever it carried.
//  - Short: the link delivers under kShortPercent, kShortSeconds in a row - or the device stopped to
//    buffer with the link under kRoomPercent: the stride doubles (four times under half), to
//    kMostStride. Not again until the sends in the window are of frames made after that step (until
//    then it gets the heavier ones made before: raising on what they say would run to the most).
//  - Room: kRoomPercent or more (or ours) with no stop, `calm_needed` seconds: a third lower.
//    A step down that is short again within kSoon doubles the calm needed (to kMostCalm); a calm
//    minute at every frame forgives it - every hold ends.
//  - Catching up (over kCatchUpPercent: the device refilling what it holds, as fast as the link
//    lets it - after a stop, or a step up, as it reads the lighter frames for the heavier it played)
//    shows what the link carries at most: less than a third lower would need (need_at) holds the
//    stride `hold_seconds` (kFitHold, doubled by each step down short again soon, to kMostHold;
//    reset with the calm). One that carries enough lifts the hold (a new track's start is one).
//    (2026-12-25, a mock capped at 8 Mbit/s: back to every frame on the catch-up, short again in
//    9 s.) A step down is a try: on a link still short it costs a stop - the device holds ~2 s of
//    the heavier stream by the time the shortfall shows in what it reads - so tries get rarer.
//  - After a step down the device still plays the lighter frames it holds, and reads the heavier
//    ones only as they make room - less than real time, the link not short: a share under
//    kShortPercent is not judged until it plays frames made after the step (a stop still is).
// The device not playing (paused, or not yet) is not judged, and its seconds leave the window: it
// reads nothing, and that is not the link. A pure function of what it is told (tests/test_link_steps.cpp). A
// new stream (a seek, a skip) counts afresh: new_stream(). The link is the same, so the stride stays.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "core/attributes.h"

namespace foc::video {

class LinkSteps {
 public:
  static constexpr std::uint32_t kMostStride = 30;    // (2 new a second at 60)
  static constexpr std::size_t kWindow = 3;           // seconds measured over
  static constexpr std::uint32_t kShortPercent = 85;  // the link delivers under this share: short
  static constexpr std::uint32_t kRoomPercent = 97;   // this share or more: room
  static constexpr std::uint32_t kHalfPercent = 50;   // under this: four times the stride at once
  static constexpr std::uint32_t kOursPercent = 30;   // TCP had nothing of ours this share of the time
  static constexpr std::uint32_t kShortSeconds = 2;
  static constexpr std::uint32_t kSettleMs = 2000;       // of the stream, sent after a step: its frames
  static constexpr std::uint32_t kPlayingMs = 500;       // the device's position on this much a second
  static constexpr std::uint32_t kFirstCalm = 5;         // seconds
  static constexpr std::uint32_t kMostCalm = 60;         // seconds
  static constexpr std::uint32_t kSoon = 15;             // seconds: a step down short again this soon
  static constexpr std::uint32_t kCatchUpPercent = 105;  // over this share: the device catching up
  static constexpr std::uint32_t kFitHold = 30;          // seconds: a catch-up short of a step down
  static constexpr std::uint32_t kMostHold = 240;        // seconds
  // A second of the stream at a stride s weighs about (kFixedPercent + (100 - kFixedPercent) / s)%
  // of one at every frame - the sound, the keyframes and what a repeat costs do not shrink. Measured
  // at a constant bitrate (2026-12-24/25): 1 in 2 kept 54-60%, 1 in 4 ~40%, 1 in 10 ~30%.
  static constexpr std::uint64_t kFixedPercent = 20;

  enum class Why : std::uint8_t {
    None,   // as it was
    Short,  // raised: the link carries less than the stream
    Room,   // a step lower: the link has room again
  };

  // The stream's counts so far (each only grows; one that goes back is a new connection).
  struct Second {
    std::uint64_t at_ms = 0;            // the clock
    std::uint64_t sent_bytes = 0;       // the stream's bytes sent
    std::uint64_t sent_sound = 0;       // the sound frames those sends reach
    std::uint64_t delivered_bytes = 0;  // the bytes the device has acknowledged
    std::uint64_t played_sound = 0;     // the sound frames the device has played
    std::uint64_t ours_ms = 0;          // TCP had nothing of ours to send
    std::uint32_t stalls = 0;           // the device's stops to buffer
    std::uint32_t sample_rate = 0;
  };

  [[nodiscard]] std::uint32_t stride() const noexcept { return stride_; }
  // The last second's measures, for the telling: kbit/s carried and needed, the share delivered (%).
  [[nodiscard]] std::uint32_t carried_kbps() const noexcept { return carried_kbps_; }
  [[nodiscard]] std::uint32_t stream_kbps() const noexcept { return stream_kbps_; }
  [[nodiscard]] std::uint32_t share_percent() const noexcept { return share_; }

  void new_stream() noexcept {
    count_ = 0;
    settle_sound_ = 0;
    turned_played_ = 0;
    short_ = 0;
    calm_ = 0;
  }

  // Once a second: the stride from now on, and why it changed.
  Why second(const Second& now) noexcept {
    constexpr std::uint64_t kMillisPerSecond = 1000;
    ++seconds_;
    if (count_ != 0 && went_back(newest(), now)) {
      count_ = 0;  // a new connection: its counts begin again
    }
    const Second before = count_ != 0 ? newest() : now;
    push(now);
    // The window begins after the last step's frames are sent (settle_sound_), and once the device
    // plays the frames made after a step down (turned_played_).
    while (count_ > 2 && (oldest().sent_sound < settle_sound_ || oldest().played_sound < turned_played_)) {
      pop_oldest();
    }
    const std::uint64_t rate = std::max<std::uint32_t>(now.sample_rate, 1);
    const bool stalled = now.stalls > before.stalls;
    const bool playing =
        (now.played_sound - std::min(now.played_sound, before.played_sound)) * kMillisPerSecond / rate >=
        kPlayingMs;
    if (!playing && !stalled) {
      keep_newest();  // the device does not play: not the link, and not the window's either
      short_ = 0;
      return Why::None;
    }
    if (count_ < 2) {
      return Why::None;  // nothing measured yet
    }
    const Measure measured = measure(now, rate);
    if (weight_ == 0) {
      return Why::None;  // nothing sent yet
    }
    const bool full = count_ == kWindow + 1;
    const bool turning = now.played_sound < turned_played_;  // (it plays what it held before a step down)
    if (!measured.ours &&
        ((full && !turning && share_ < kShortPercent) || (stalled && share_ < kRoomPercent))) {
      return raise(now, rate, stalled);
    }
    short_ = 0;
    return maybe_lower(now, rate, measured, full && !stalled);
  }

 private:
  struct Measure {
    std::uint64_t carried = 0;  // bytes a second the device acknowledged
    bool ours = false;          // TCP had nothing of ours to send kOursPercent of the time
  };

  // The window's figures: what the link carried, what the stream weighs, the share.
  Measure measure(const Second& now, std::uint64_t rate) noexcept {
    constexpr std::uint64_t kMillisPerSecond = 1000;
    constexpr std::uint64_t kBitsPerByte = 8;
    constexpr std::uint64_t kPercent = 100;
    const Second& first = oldest();
    const std::uint64_t wall_ms = std::max<std::uint64_t>(now.at_ms - first.at_ms, 1);
    const std::uint64_t media_ms = (now.sent_sound - first.sent_sound) * kMillisPerSecond / rate;
    const std::uint64_t carried = (now.delivered_bytes - first.delivered_bytes) * kMillisPerSecond / wall_ms;
    if (media_ms != 0) {
      weight_ = (now.sent_bytes - first.sent_bytes) * kMillisPerSecond / media_ms;  // bytes a stream second
    }
    carried_kbps_ = static_cast<std::uint32_t>(carried * kBitsPerByte / kMillisPerSecond);
    stream_kbps_ = static_cast<std::uint32_t>(weight_ * kBitsPerByte / kMillisPerSecond);
    share_ =
        weight_ == 0
            ? static_cast<std::uint32_t>(kPercent)
            : static_cast<std::uint32_t>(std::min<std::uint64_t>(carried * kPercent / weight_, UINT32_MAX));
    return {.carried = carried, .ours = (now.ours_ms - first.ours_ms) * kPercent >= wall_ms * kOursPercent};
  }

  // Short this second: the stride raised once it has been short kShortSeconds (at once on a stop).
  Why raise(const Second& now, std::uint64_t rate, bool stalled) noexcept {
    calm_ = 0;
    short_ = stalled ? kShortSeconds : std::min(short_ + 1, kShortSeconds);
    if (short_ < kShortSeconds || stride_ >= kMostStride || now.sent_sound < settle_sound_) {
      return Why::None;
    }
    if (lowered_ && seconds_ < lowered_at_ + kSoon) {
      calm_needed_ = std::min(calm_needed_ * 2, kMostCalm);  // that step down was too soon
      hold_seconds_ = std::min(hold_seconds_ * 2, kMostHold);
    }
    constexpr std::uint32_t kTwice = 2;
    constexpr std::uint32_t kFourTimes = 4;
    stride_ = std::min(stride_ * (share_ < kHalfPercent ? kFourTimes : kTwice), kMostStride);
    settle_sound_ = settled(now, rate);  // (its frames come after those made already are sent)
    short_ = 0;
    return Why::Short;
  }

  // Not short: a catch-up's word on a step down, the calm counted, and a third lower once it is enough.
  Why maybe_lower(const Second& now, std::uint64_t rate, const Measure& measured, bool judged) noexcept {
    constexpr std::uint64_t kPercent = 100;
    if (judged && stride_ > 1 && share_ > kCatchUpPercent) {
      // The link at its most: a third lower would not fit - or would.
      held_until_ =
          measured.carried * kPercent < need_at(lower()) * kRoomPercent ? seconds_ + hold_seconds_ : 0;
    }
    if (!judged || (!measured.ours && share_ < kRoomPercent)) {
      calm_ = 0;
      return Why::None;
    }
    ++calm_;
    if (stride_ == 1) {
      if (calm_ >= kMostCalm) {
        calm_needed_ = kFirstCalm;  // a calm minute at every frame: forgiven
        hold_seconds_ = kFitHold;
        calm_ = 0;
      }
      return Why::None;
    }
    if (calm_ < calm_needed_ || seconds_ < held_until_) {
      return Why::None;
    }
    stride_ = lower();
    turned_played_ = settled(now, rate);  // (the device holds what is sent; then the frames made before)
    lowered_ = true;
    lowered_at_ = seconds_;
    calm_ = 0;
    return Why::Room;
  }

  // The sound position, on the sends' scale, that frames made after a step begin at: past those made
  // already (~1.4 s of the stream ahead).
  [[nodiscard]] static std::uint64_t settled(const Second& now, std::uint64_t rate) noexcept {
    constexpr std::uint64_t kMillisPerSecond = 1000;
    return now.sent_sound + ((std::uint64_t{kSettleMs} * rate) / kMillisPerSecond);
  }

  [[nodiscard]] std::uint32_t lower() const noexcept {
    return std::max(1U, stride_ - std::max(1U, stride_ / 3));
  }
  // Bytes a second of the stream at `stride`, from what it weighs at this one (kFixedPercent).
  [[nodiscard]] std::uint64_t need_at(std::uint32_t stride) const noexcept {
    constexpr std::uint64_t kPercent = 100;
    const auto at = [](std::uint64_t of) {
      return (kFixedPercent * of) + (kPercent - kFixedPercent);
    };  // x of
    return weight_ * at(stride) * stride_ / (at(stride_) * std::max(stride, 1U));
  }
  [[nodiscard]] static bool went_back(const Second& was, const Second& now) noexcept {
    return now.sent_bytes < was.sent_bytes || now.sent_sound < was.sent_sound ||
           now.delivered_bytes < was.delivered_bytes || now.ours_ms < was.ours_ms || now.at_ms < was.at_ms;
  }
  [[nodiscard]] const Second& oldest() const noexcept FOC_LIFETIMEBOUND { return ring_.at(first_); }
  [[nodiscard]] const Second& newest() const noexcept FOC_LIFETIMEBOUND {
    return ring_.at((first_ + count_ - 1) % ring_.size());
  }
  void push(const Second& now) noexcept {
    if (count_ == ring_.size()) {
      pop_oldest();
    }
    ring_.at((first_ + count_) % ring_.size()) = now;
    ++count_;
  }
  void keep_newest() noexcept {
    first_ = (first_ + count_ - 1) % ring_.size();
    count_ = 1;
  }
  void pop_oldest() noexcept {
    first_ = (first_ + 1) % ring_.size();
    --count_;
  }

  std::array<Second, kWindow + 1> ring_{};
  std::uint64_t seconds_ = 0;
  std::uint64_t lowered_at_ = 0;
  std::uint64_t settle_sound_ = 0;   // the sends' sound position the last step's frames begin at
  std::uint64_t turned_played_ = 0;  // the device's, the frames made after the last step down begin at
  std::uint64_t held_until_ = 0;     // (seconds_) no step down before: a catch-up showed it would not fit
  std::uint64_t weight_ = 0;         // bytes a second of the stream, as last measured
  std::size_t first_ = 0;
  std::size_t count_ = 0;
  std::uint32_t stride_ = 1;
  std::uint32_t calm_needed_ = kFirstCalm;
  std::uint32_t hold_seconds_ = kFitHold;
  std::uint32_t calm_ = 0;
  std::uint32_t short_ = 0;
  std::uint32_t carried_kbps_ = 0;
  std::uint32_t stream_kbps_ = 0;
  std::uint32_t share_ = 100;
  bool lowered_ = false;
};

}  // namespace foc::video
