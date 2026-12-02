// Keeps a picture stream under its ceiling (level_limits.h) by our own hand, frame by
// frame, without restarting anything: in quality mode an encoder spends what the picture
// asks, and a busy picture at 2160p asked 85 Mbit/s of a device that takes 46 (the user's
// cast, 2026-12-02). Measured on this PC's encoders (tests/test_encoder_qp.cpp): they take
// a quantiser a frame, exactly, and a few steps of it halve a frame's size.
//
// The reckoning is a bucket of bits a second deep: each frame's bits go in, each frame's
// share of the ceiling drains out (a held picture - one not encoded - drains its share
// too); what would overflow it is not kept. While it stays under half full the encoder is
// left to itself. When it fills past half, the guard takes the quantiser over, from what
// the encoder was using, and raises it a step every two frames - while the last few
// frames are still over their share: a bucket that is full but draining needs no more
// (raising on a backlog alone overshoots, to the coarsest quantiser, for a picture a few
// steps would carry). Once the bucket is empty it lets the quantiser down a step every
// quarter second, never below where it took it over. Should even the coarsest (51) not
// keep it under, it calls for help: every other new picture is held - not encoded; the
// frame before stays on the screen a frame longer - until the bucket has been empty for
// three seconds. That is a sign the picture is too heavy for the stream as set, not a
// way to run: it is counted, and said.
#pragma once

#include <algorithm>
#include <cstdint>

#include "core/attributes.h"

namespace foc::video {

// What the guard did for a picture's stream, for the Video page: frames encoded with the
// quantiser raised, the coarsest it went to, pictures held for weight, how often.
struct WeightFigures {
  std::uint64_t frames_raised = 0;
  std::uint32_t highest = 0;
  std::uint64_t held = 0;
  std::uint64_t episodes = 0;
  std::uint64_t help_episodes = 0;
  std::uint32_t quantiser = 0;  // now; 0: the encoder's own
  bool helping = false;         // holding every other picture now
};

class RateGuard {
 public:
  static constexpr std::uint32_t kCoarsest = 51;  // H.264's and HEVC's largest quantiser
  static constexpr std::uint32_t kFallbackBase = 26;  // when the encoder does not say its QP

  struct Figures {
    std::uint64_t frames_raised = 0;   // frames encoded with the quantiser raised above where it was taken
    std::uint32_t highest = 0;         // the coarsest quantiser it went to
    std::uint64_t held = 0;            // pictures held for weight (the call for help)
    std::uint64_t episodes = 0;        // times it took the quantiser over
    std::uint64_t help_episodes = 0;   // times it called for help
  };

  RateGuard(std::uint32_t ceiling_kbps, std::uint32_t frames_per_second) noexcept
      : per_frame_(static_cast<std::int64_t>(ceiling_kbps) * kBitsPerKilobit /
                   std::max<std::uint32_t>(frames_per_second, 1)),
        capacity_(static_cast<std::int64_t>(ceiling_kbps) * kBitsPerKilobit),
        frames_per_second_(std::max<std::uint32_t>(frames_per_second, 1)) {}

  // A frame came out: its size, and the quantiser the encoder says it used (0: it does
  // not say).
  void came_out(std::uint64_t bytes, std::uint32_t quantiser) noexcept {
    if (quantiser != 0 && qp_ == 0) {
      own_ = quantiser;  // the encoder's own, while it is left to itself
    }
    fill(static_cast<std::int64_t>(bytes) * kBitsPerByte);
    if (qp_ > base_ && qp_ != 0) {
      ++figures_.frames_raised;
    }
  }

  // A picture's slot passed without a frame (held: unchanged, or held for weight).
  void held() noexcept { fill(0); }

  // The quantiser for the next picture given; 0: the encoder's own.
  [[nodiscard]] std::uint32_t next_quantiser() const noexcept { return qp_; }

  // Whether the next new picture is to be held for weight (asked once a picture: every
  // other one is, while help is called for). Counts the ones it holds.
  [[nodiscard]] bool hold_for_weight() noexcept {
    if (!helping_) {
      return false;
    }
    alternate_ = !alternate_;
    if (alternate_) {
      ++figures_.held;
    }
    return alternate_;
  }

  [[nodiscard]] bool helping() const noexcept { return helping_; }
  [[nodiscard]] bool steering() const noexcept { return qp_ != 0; }
  [[nodiscard]] const Figures& figures() const noexcept FOC_LIFETIMEBOUND { return figures_; }

 private:
  static constexpr std::int64_t kBitsPerKilobit = 1000;
  static constexpr std::int64_t kBitsPerByte = 8;

  void fill(std::int64_t bits) noexcept {
    constexpr std::int64_t kRecentFrames = 8;
    level_ = std::clamp<std::int64_t>(level_ + bits - per_frame_, 0, capacity_);
    recent_ += (bits - recent_) / kRecentFrames;  // the last few slots' bits, smoothed
    ++frame_;
    const bool full = level_ * 2 > capacity_;           // past half full
    const bool fuller = level_ * 4 > capacity_ * 3;     // past three quarters
    const bool over_rate = recent_ > per_frame_;        // and still filling
    if (full && qp_ == 0) {
      base_ = own_ != 0 ? own_ : kFallbackBase;
      qp_ = std::min(base_ + 2, kCoarsest);
      ++figures_.episodes;
    } else if (full && over_rate && frame_ % 2 == 0 && qp_ != 0 && qp_ < kCoarsest) {
      ++qp_;
    } else if (level_ == 0 && qp_ > base_ && frame_ % std::max<std::uint32_t>(frames_per_second_ / 4, 1) == 0) {
      --qp_;
    }
    figures_.highest = std::max(figures_.highest, qp_);
    // The call for help: at the coarsest quantiser and still filling, for a second.
    over_at_coarsest_ = qp_ == kCoarsest && fuller && over_rate ? over_at_coarsest_ + 1 : 0;
    if (!helping_ && over_at_coarsest_ >= frames_per_second_) {
      helping_ = true;
      ++figures_.help_episodes;
    }
    empty_for_ = level_ == 0 ? empty_for_ + 1 : 0;
    if (helping_ && empty_for_ >= frames_per_second_ * 3) {
      helping_ = false;
    }
  }

  std::int64_t per_frame_;
  std::int64_t capacity_;
  std::int64_t level_ = 0;
  std::int64_t recent_ = 0;  // bits a slot, over the last few
  std::uint64_t frame_ = 0;
  Figures figures_;
  std::uint32_t frames_per_second_;
  std::uint32_t own_ = 0;   // the encoder's own quantiser, last seen while left to itself
  std::uint32_t base_ = 0;  // where it was taken over
  std::uint32_t qp_ = 0;    // the quantiser given; 0: the encoder's own
  std::uint32_t over_at_coarsest_ = 0;
  std::uint32_t empty_for_ = 0;
  bool helping_ = false;
  bool alternate_ = false;
};

}  // namespace foc::video
