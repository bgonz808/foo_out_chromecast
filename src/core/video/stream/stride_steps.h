// Frames on demand: how many frames share one new picture (the stride) while the encoder
// cannot keep up - one frame in `stride` gets a new picture, the others are held, evenly,
// so the picture moves at a steady lower rate (at 60 a second: 1 in 2 is 30, 1 in 3 is 20,
// 1 in 4 is 15, 1 in 5 is 12). A pure function of what it is told once a second
// (tests/test_stride_steps.cpp); the pipeline (video_pipeline.cpp, pace_stride) tells it
// whether the picture fell behind or was calm, and what the encoder did.
//
// The rules:
//  - Falling behind: raised - towards what the encoder took this second, at most doubling
//    a second, at most kMostStride.
//  - Calm: lowered a step after a calm of `calm_needed` seconds; the calm needed doubles
//    (to a minute) when a lower step fell behind again within kSoon, and is forgiven after
//    a calm minute at every frame.
//  - The cause gone: when the encoder's calls are a kQuicker-th of what they were while
//    the picture fell behind - its card is free again: a heavy preset ended - the stride
//    is halved after kFirstCalm calm seconds, whatever calm the steps needed. Measured
//    2026-12-07 (projectM at 2160p60, three runs): after a heavy preset, the encoder's
//    longest call went from 80-240 ms to under 1 ms, but one step every 6 s left the
//    stride at 1 in 11 to 1 in 2 for 35-50 s - 5 to 30 new pictures a second where the
//    encoder could take 60. When a halving falls behind again within kSoon, halvings wait
//    a minute (and the steps' calm doubles, as above): a hold that ends.
//    Quick is judged on the calm's latest kFirstCalm seconds, each of them quick - not on
//    its slowest: the first calm second can still hold the slow stretch's last call.
//    Measured 2026-12-25 (projectM and MilkDrop 2 at 2160p60, a laptop slowing itself to
//    a tenth): that call (~99 ms against ~150) hid the quick encoder for the whole calm,
//    and the stride stayed at 1 in 8-9 - 7 new pictures a second - with the encoder back
//    at 5-13 ms.
#pragma once

#include <algorithm>
#include <cstdint>

namespace foc::video {

class StrideSteps {
 public:
  static constexpr std::uint32_t kMostStride = 12;  // (5 a second at 60)
  static constexpr std::uint32_t kFirstCalm = 3;    // seconds
  static constexpr std::uint32_t kMostCalm = 60;    // seconds
  static constexpr std::uint32_t kSoon = 10;        // seconds: a lowering that fell behind this soon
  static constexpr std::uint32_t kQuicker = 8;      // the encoder's calls this much quicker: the cause gone

  enum class Why : std::uint8_t {
    None,       // as it was
    Behind,     // raised: the picture fell behind
    Calm,       // a step lower after a calm
    CauseGone,  // halved: the encoder is quick again
  };

  struct Second {
    bool falling_behind = false;
    bool calm = false;
    std::uint32_t frames_per_second = 0;  // the picture's rate
    std::uint32_t encoded = 0;            // frames the encoder made this second, repeats left out
    std::uint32_t longest_call_us = 0;    // the encoder's longest call this second
  };

  [[nodiscard]] std::uint32_t stride() const noexcept { return stride_; }

  // Once a second: the stride from now on, and why it changed (None: it did not).
  Why second(const Second& second) noexcept {
    ++seconds_;
    const std::uint32_t before = stride_;
    Why why = Why::None;
    if (second.falling_behind) {
      why = behind(second);
    } else if (second.calm) {
      ++calm_;
      const bool quick = slow_call_us_ != 0 &&
                         static_cast<std::uint64_t>(second.longest_call_us) * kQuicker <= slow_call_us_;
      quick_ = quick ? quick_ + 1 : 0;
      why = maybe_lower();
    } else {
      calm_ = 0;
      quick_ = 0;
    }
    if (stride_ == 1 && before == 1 && second.calm && calm_ >= kMostCalm) {
      calm_needed_ = kFirstCalm;  // a calm minute at every frame: forgiven
      calm_ = 0;
    }
    if (stride_ == 1) {
      slow_call_us_ = 0;  // (the next time it falls behind sets it anew)
    }
    return why;
  }

 private:
  [[nodiscard]] Why behind(const Second& second) noexcept {
    const std::uint32_t encoded = std::max(second.encoded, 1U);
    const std::uint32_t needed = (std::max(second.frames_per_second, 1U) + encoded - 1) / encoded;
    if (lowered_at_ != 0 && seconds_ - lowered_at_ < kSoon) {
      calm_needed_ = std::min(calm_needed_ * 2, kMostCalm);
      if (halved_at_ == lowered_at_) {
        no_halving_until_ = seconds_ + kMostCalm;
      }
    }
    lowered_at_ = 0;
    halved_at_ = 0;
    slow_call_us_ = std::max(slow_call_us_, second.longest_call_us);
    calm_ = 0;
    quick_ = 0;
    // (At most twice the stride at a time: a slow second - the encoder's first pictures -
    // overstates what is needed.)
    const std::uint32_t raised = std::min({std::max(stride_ + 1, needed), stride_ * 2, kMostStride});
    const bool changed = raised != stride_;
    stride_ = raised;
    return changed ? Why::Behind : Why::None;
  }

  [[nodiscard]] Why maybe_lower() noexcept {
    if (stride_ <= 1) {
      return Why::None;
    }
    const bool cause_gone = quick_ >= kFirstCalm && seconds_ >= no_halving_until_;
    if (!cause_gone && calm_ < calm_needed_) {
      return Why::None;
    }
    stride_ = cause_gone ? (stride_ + 1) / 2 : stride_ - 1;
    calm_ = 0;
    quick_ = 0;
    lowered_at_ = seconds_;
    halved_at_ = cause_gone ? seconds_ : 0;
    return cause_gone ? Why::CauseGone : Why::Calm;
  }

  std::uint32_t stride_ = 1;
  std::uint32_t calm_ = 0;                  // calm seconds in a row
  std::uint32_t calm_needed_ = kFirstCalm;  // for a step lower
  std::uint32_t quick_ = 0;                 // calm seconds in a row with the encoder's calls quick
  std::uint32_t slow_call_us_ = 0;          // its longest call while the picture fell behind
  std::uint32_t seconds_ = 0;               // seconds told (136 years of them)
  std::uint32_t lowered_at_ = 0;            // the second of the last lowering (0: none since)
  std::uint32_t halved_at_ = 0;             // the second of the last halving (0: none since)
  std::uint32_t no_halving_until_ = 0;      // a halving fell behind: none before this second
};

}  // namespace foc::video
