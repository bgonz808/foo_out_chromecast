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
//    buffer with the link under kRoomPercent: the stride goes at once to the smallest whose stream
//    (weight_at) fits in kAimPercent of what the link carries now (the window's or the last
//    second's, the less: shedding too much costs new frames for a while, too little a stop), to
//    kMostStride - kMostRaise times the stride at most if not even that would fit (a stop with
//    nothing carried is an outage as often as a slow link). It is judged by what its frames will
//    weigh while the heavier ones made before it are still sent, and measured once the window holds
//    only its own. (Doubling, then waiting for that measure, let a ~4 Mbit/s link drain the device
//    for 5 s, 2026-12-25: the wait is ~5 s of the clock at half speed.)
//  - A stream's weight at a stride s, as a share of every frame's: fixed + (100 - fixed) / s percent -
//    the sound, the keyframes and what a repeat costs do not shrink. The fixed share is learned from
//    the weights measured at every frame and at a stride (kFixedPercent until then), each from a
//    window the link kept up with: short, the device's need slows, pictures are made late and the
//    sound goes on without them - a 2160p stream of 16.3 Mbit/s read 8-11 (2026-12-25) - so a short
//    window says only that the stream weighs at least that (what is learned from it: more, if so;
//    and at a raise with nothing learned yet, what it read). Measured at
//    a constant bitrate (2026-12-24/25): 1 in 2 kept 54-60%, 1 in 3 49%, 1 in 4 ~40%, 1 in 10 ~30%
//    at 1080p; 2160p HEVC a little less (1 in 2 60%, 1 in 4 37%, 1 in 20 15%).
//  - Room: kRoomPercent or more (or ours) with no stop, `calm_needed` seconds, as measured (a
//    prediction may raise the stride, never lower it): a third lower.
//    A step down that is short again within kSoon doubles the calm needed (to kMostCalm); a calm
//    minute at every frame forgives it - every hold ends.
//  - The link at its most: what it carried short, or catching up (over kCatchUpPercent: the device
//    refilling what it holds as fast as the link lets it - after a stop, or a step up, as it reads
//    the lighter frames for the heavier it played; the most of those). Otherwise the device reads
//    what it plays, and what is carried says nothing of the link. A step down to a stream over
//    kRoomPercent of it waits until it is `hold_seconds` old (kFitHold, doubled by each step down
//    short again soon, to kMostHold; reset with the calm). (2026-12-25, a mock capped at 8 Mbit/s:
//    back to every frame on the catch-up, short again in 9 s.) A step down is still a try: on a
//    link still short it costs a stop - the device holds ~2 s of the heavier stream by the time the
//    shortfall shows in what it reads - so tries get rarer.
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
  static constexpr std::uint32_t kAimPercent = 80;    // a raised stream within this share of the link
  static constexpr std::uint32_t kMostRaise = 4;      // times the stride, at once, when nothing fits
  static constexpr std::uint32_t kOursPercent = 30;   // TCP had nothing of ours this share of the time
  static constexpr std::uint32_t kShortSeconds = 2;
  static constexpr std::uint32_t kSettleMs = 2000;       // of the stream, sent after a step: its frames
  static constexpr std::uint32_t kPlayingMs = 500;       // the device's position on this much a second
  static constexpr std::uint32_t kFirstCalm = 5;         // seconds
  static constexpr std::uint32_t kMostCalm = 60;         // seconds
  static constexpr std::uint32_t kSoon = 15;             // seconds: a step down short again this soon
  static constexpr std::uint32_t kCatchUpPercent = 105;  // over this share: the device catching up
  static constexpr std::uint32_t kFitHold = 30;          // seconds: the link at its most, kept
  static constexpr std::uint32_t kMostHold = 240;        // seconds
  static constexpr std::uint64_t kFixedPercent = 20;  // of a stream's weight that does not shrink, at first
  static constexpr std::uint64_t kLeastFixed = 10;
  static constexpr std::uint64_t kMostFixed = 60;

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
    // The window begins once the device plays the frames made after a step down (turned_played_).
    while (count_ > 2 && oldest().played_sound < turned_played_) {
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
      return raise(now, rate, measured.now, stalled);
    }
    short_ = 0;
    return maybe_lower(now, rate, measured, full && !stalled);
  }

 private:
  struct Measure {
    std::uint64_t carried = 0;  // bytes a second the device acknowledged
    std::uint64_t now = 0;      // ... the window's or the last second's, the less
    bool ours = false;          // TCP had nothing of ours to send kOursPercent of the time
    bool settled = false;       // the window holds only this stride's frames: the weight measured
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
    bool settled = false;
    if (media_ms != 0) {
      weight_ = (now.sent_bytes - first.sent_bytes) * kMillisPerSecond / media_ms;  // bytes a stream second
      settled = first.sent_sound >= settle_sound_ && media_ms >= kMillisPerSecond;
      if (settled && (carried * kPercent >= weight_ * kShortPercent || weight_ > weight_at(stride_))) {
        learn(weight_);
      }
    }
    const std::uint64_t needed = weight_at(stride_);
    carried_kbps_ = static_cast<std::uint32_t>(carried * kBitsPerByte / kMillisPerSecond);
    stream_kbps_ = static_cast<std::uint32_t>(needed * kBitsPerByte / kMillisPerSecond);
    share_ =
        needed == 0
            ? static_cast<std::uint32_t>(kPercent)
            : static_cast<std::uint32_t>(std::min<std::uint64_t>(carried * kPercent / needed, UINT32_MAX));
    const Second& last = ring_.at((first_ + count_ - 2) % ring_.size());
    const std::uint64_t last_ms = std::max<std::uint64_t>(now.at_ms - last.at_ms, 1);
    const std::uint64_t last_carried =
        (now.delivered_bytes - last.delivered_bytes) * kMillisPerSecond / last_ms;
    return {.carried = carried,
            .now = std::min(carried, last_carried),
            .ours = (now.ours_ms - first.ours_ms) * kPercent >= wall_ms * kOursPercent,
            .settled = settled};
  }

  // Short this second: the stride raised once it has been short kShortSeconds (at once on a stop).
  Why raise(const Second& now, std::uint64_t rate, std::uint64_t carried, bool stalled) noexcept {
    constexpr std::uint64_t kPercent = 100;
    calm_ = 0;
    short_ = stalled ? kShortSeconds : std::min(short_ + 1, kShortSeconds);
    if (short_ < kShortSeconds || stride_ >= kMostStride) {
      return Why::None;
    }
    if (lowered_ && seconds_ < lowered_at_ + kSoon) {
      calm_needed_ = std::min(calm_needed_ * 2, kMostCalm);  // that step down was too soon
      hold_seconds_ = std::min(hold_seconds_ * 2, kMostHold);
    }
    if (basis_stride_ == 0) {
      basis_weight_ = weight_;  // (nothing learned yet: short from the first, what it read)
      basis_stride_ = stride_;
    }
    std::uint32_t raised = std::min(stride_ * kMostRaise, kMostStride);  // (not even the lightest fits)
    if (weight_at(kMostStride) * kPercent <= carried * kAimPercent) {
      raised = stride_ + 1;
      while (raised < kMostStride && weight_at(raised) * kPercent > carried * kAimPercent) {
        ++raised;
      }
    }
    stride_ = raised;
    most_carried_ = carried;  // (the link at its most: the device is short)
    most_until_ = seconds_ + hold_seconds_;
    settle_sound_ = settled(now, rate);  // (its frames come after those made already are sent)
    short_ = 0;
    return Why::Short;
  }

  // Not short: a catch-up's word on a step down, the calm counted, and a third lower once it is enough.
  Why maybe_lower(const Second& now, std::uint64_t rate, const Measure& measured, bool judged) noexcept {
    if (judged && stride_ > 1 && share_ > kCatchUpPercent) {
      most_carried_ = seconds_ < most_until_ ? std::max(most_carried_, measured.carried) : measured.carried;
      most_until_ = seconds_ + hold_seconds_;
    }
    if (!judged || !measured.settled || (!measured.ours && share_ < kRoomPercent)) {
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
    if (calm_ < calm_needed_ || !fits(lower())) {
      return Why::None;
    }
    stride_ = lower();
    turned_played_ = settled(now, rate);  // (the device holds what is sent; then the frames made before)
    settle_sound_ = turned_played_;       // (and measured once the window holds only its own)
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
  // The stream at `stride` within kRoomPercent of the link at its most (or that is too old to say).
  [[nodiscard]] bool fits(std::uint32_t stride) const noexcept {
    constexpr std::uint64_t kPercent = 100;
    return seconds_ >= most_until_ || weight_at(stride) * kPercent <= most_carried_ * kRoomPercent;
  }
  // Bytes a second of the stream at `stride`: from its weight measured at a stride (the basis), with
  // the fixed share; the last measured weight at this stride before any basis.
  [[nodiscard]] std::uint64_t weight_at(std::uint32_t stride) const noexcept {
    constexpr std::uint64_t kPercent = 100;
    const std::uint64_t fixed = fixed_percent_;
    const auto at = [fixed](std::uint64_t of) { return (fixed * of) + (kPercent - fixed); };  // x of
    const std::uint64_t weight = basis_stride_ != 0 ? basis_weight_ : weight_;
    const std::uint64_t from = basis_stride_ != 0 ? basis_stride_ : stride_;
    return weight * at(stride) * from / (at(from) * std::max(stride, 1U));
  }
  // A weight measured at this stride: the basis, and with every frame's the fixed share.
  void learn(std::uint64_t weight) noexcept {
    constexpr std::uint64_t kPercent = 100;
    basis_weight_ = weight;
    basis_stride_ = stride_;
    if (stride_ == 1) {
      full_weight_ = weight;
    } else if (full_weight_ != 0) {
      // weight / full = fixed + (1 - fixed) / s, so fixed = (s * weight / full - 1) / (s - 1).
      const std::uint64_t scaled = stride_ * weight * kPercent / full_weight_;  // (s * weight / full, %)
      const std::uint64_t fixed = (std::max(scaled, kPercent) - kPercent) / (stride_ - 1);
      fixed_percent_ = std::clamp(fixed, kLeastFixed, kMostFixed);
    }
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
  std::uint64_t most_carried_ = 0;   // bytes a second: the link at its most, short or catching up...
  std::uint64_t most_until_ = 0;     // ... and the second (seconds_) that stops being so
  std::uint64_t weight_ = 0;         // bytes a second of the stream, as last measured
  std::uint64_t basis_weight_ = 0;   // as measured with only one stride's frames in the window...
  std::uint64_t full_weight_ = 0;    // ... and at every frame
  std::uint64_t fixed_percent_ = kFixedPercent;
  std::uint32_t basis_stride_ = 0;  // (0: none yet)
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
