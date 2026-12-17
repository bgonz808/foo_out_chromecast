// Keeps a picture stream under its ceiling (level_limits.h) by our own hand, frame by
// frame, without restarting anything: in quality mode an encoder spends what the picture
// asks, and a busy picture at 2160p asked 85 Mbit/s of a device that takes 46 (the user's
// cast, 2026-12-02). Measured on this PC's encoders (tests/test_encoder_qp.cpp): they take
// a quantiser a frame, exactly.
//
// It goes by a model, not by trying (the user: "Based on frame type compositions, and the
// amount we have overshot by ... could we have a control system that modulates the qp per
// type? We'd know roughly from bitrate history the impact of each modulation. So the
// hunting should be fastest safest convergences rather than fully brute force"). For each
// kind of frame - keyframes, and the rest - a frame's bits are taken to halve every so
// many steps of quantiser: log2(bits) = complexity - qp / slope. Both are learned from the
// frames as they come out: the complexity follows a heavier picture at once and a lighter
// one slowly, the slope from
// frames of a kind at different quantisers (measured, it is not one figure: about 4.5
// steps a halving near QP 25, 2.5 near 35 - so it is learned, bounded, and a figure too
// shallow is the safe side: the prediction then errs heavy). The stream's make-up is
// known: a keyframe every so many seconds, the rest predicted frames.
//
// While a second's bucket of bits stays under half full - or under a quarter, with the
// last frames over their share - the encoder is left to itself. Past that, the guard
// takes the quantisers over and from then, each frame, chooses the
// finest pair whose predicted second fits what is left of the budget - the predicted
// frames at that quantiser, the keyframes two steps finer (they are what the others are
// drawn from) but never so heavy that one would take more than two fifths of the bucket.
// Coarser is taken at once (a stream over its ceiling stalls the device: safety first);
// finer one step a quarter second at most, with the bucket low, and never below where it
// took over. Should even the coarsest (51) be too heavy, it calls for help: every other
// new picture is held - not encoded; the frame before stays on the screen a frame longer
// - until the bucket has been empty for three seconds. That is a sign the picture is too
// heavy for the stream as set, not a way to run: it is counted, and said.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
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
  std::uint32_t quantiser = 0;      // predicted frames' now; 0: the encoder's own
  std::uint32_t key_quantiser = 0;  // keyframes' now
  bool helping = false;             // holding every other picture now
};

class RateGuard {
 public:
  static constexpr std::uint32_t kCoarsest = 51;      // H.264's and HEVC's largest quantiser
  static constexpr std::uint32_t kFallbackBase = 26;  // when the encoder does not say its QP
  static constexpr std::uint32_t kKeyFiner = 2;       // keyframes this many steps finer

  struct Figures {
    std::uint64_t frames_raised = 0;  // frames encoded with the quantiser raised above where it was taken
    std::uint32_t highest = 0;        // the coarsest quantiser it went to
    std::uint64_t held = 0;           // pictures held for weight (the call for help)
    std::uint64_t episodes = 0;       // times it took the quantisers over
    std::uint64_t help_episodes = 0;  // times it called for help
  };

  RateGuard(std::uint32_t ceiling_kbps, std::uint32_t frames_per_second,
            std::uint32_t keyframe_seconds = 2) noexcept
      : per_frame_(static_cast<double>(ceiling_kbps) * kBitsPerKilobit /
                   static_cast<double>(std::max<std::uint32_t>(frames_per_second, 1))),
        capacity_(static_cast<double>(ceiling_kbps) * kBitsPerKilobit),
        frames_per_second_(std::max<std::uint32_t>(frames_per_second, 1)),
        keys_per_second_(1.0 / static_cast<double>(std::max<std::uint32_t>(keyframe_seconds, 1))) {}

  // A frame came out: its size, the quantiser the encoder says it used (0: it does not
  // say), and whether it is a keyframe.
  void came_out(std::uint64_t bytes, std::uint32_t quantiser, bool key = false) noexcept {
    const double bits = static_cast<double>(bytes) * kBitsPerByte;
    std::uint32_t used = quantiser;
    if (used == 0 && qp_ != 0) {
      used = key ? key_qp_ : qp_;  // (one that does not say used what it was given)
    }
    if (quantiser != 0 && qp_ == 0) {
      own_ = quantiser;  // the encoder's own, while it is left to itself
    }
    if (used != 0) {
      learn(key ? kKey : kOther, bits, used);
    }
    if (qp_ > base_ && qp_ != 0) {
      ++figures_.frames_raised;
    }
    fill(bits);
  }

  // A picture's slot passed without a frame (held: unchanged, or held for weight).
  void held() noexcept { fill(0.0); }

  // The quantiser for the next picture given (a keyframe or not); 0: the encoder's own.
  [[nodiscard]] std::uint32_t next_quantiser(bool key = false) const noexcept { return key ? key_qp_ : qp_; }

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

  // What the model predicts a frame of a kind weighs at a quantiser, in bits.
  [[nodiscard]] double predicted_bits(bool key, std::uint32_t quantiser) const noexcept {
    return predict(key ? kKey : kOther, quantiser);
  }

 private:
  static constexpr double kBitsPerKilobit = 1000.0;
  static constexpr double kBitsPerByte = 8.0;
  static constexpr std::size_t kOther = 0;
  static constexpr std::size_t kKey = 1;
  // A frame's bits halve every this many steps, until learned (and within these bounds:
  // measured 2.5 to 4.8 on this PC; the shallow end predicts heavy - the safe side).
  static constexpr double kPriorSlope = 5.0;
  static constexpr double kLeastSlope = 2.5;
  static constexpr double kMostSlope = 8.0;
  // Until a keyframe has been seen, one is taken to weigh this many predicted frames at
  // the same quantiser (the user's 2160p stream: 15; the sandbox's 1080p: 23).
  static constexpr double kPriorKeyRatio = 16.0;

  struct Model {
    double complexity = 0.0;  // log2(bits) + qp / slope
    double slope = kPriorSlope;
    double last_log = 0.0;
    std::uint32_t last_qp = 0;
    bool seen = false;
  };

  void learn(std::size_t kind, double bits, std::uint32_t quantiser) noexcept {
    constexpr double kLeastBits = 64.0;
    // How fast the complexity follows the picture: a heavier one is believed at once (a
    // stream over its ceiling stalls the device), a lighter one slowly (one light frame
    // is not a light picture).
    constexpr double kFollowHeavier = 0.8;
    constexpr double kFollowLighter = 0.2;
    constexpr double kLearnSlope = 0.2;  // and the slope, from frames at different quantisers
    constexpr double kTeaches = 0.1;     // a size change at least this (log2) teaches the slope
    constexpr std::uint32_t kApart = 2;  // quantisers at least this far apart teach the slope
    Model& model = models_.at(kind);
    const double log = std::log2(std::max(bits, kLeastBits));
    const auto qp = static_cast<double>(quantiser);
    if (model.seen && (quantiser >= model.last_qp + kApart || model.last_qp >= quantiser + kApart)) {
      const double fell = model.last_log - log;
      if (std::abs(fell) > kTeaches) {
        const double implied = (qp - static_cast<double>(model.last_qp)) / fell;
        if (implied > 0.0) {
          model.slope = std::clamp(((1.0 - kLearnSlope) * model.slope) + (kLearnSlope * implied), kLeastSlope,
                                   kMostSlope);
        }
      }
    }
    const double estimate = log + (qp / model.slope);
    const double follow = estimate > model.complexity ? kFollowHeavier : kFollowLighter;
    model.complexity = model.seen ? ((1.0 - follow) * model.complexity) + (follow * estimate) : estimate;
    model.last_log = log;
    model.last_qp = quantiser;
    model.seen = true;
  }

  [[nodiscard]] double predict(std::size_t kind, std::uint32_t quantiser) const noexcept {
    const Model& model = models_.at(kind);
    if (!model.seen && kind == kKey) {
      return kPriorKeyRatio * predict(kOther, quantiser);
    }
    return std::exp2(model.complexity - (static_cast<double>(quantiser) / model.slope));
  }

  // The finest predicted-frame quantiser (from `least`) whose second fits `budget` bits,
  // and its keyframes' quantiser.
  struct Pair {
    std::uint32_t other = kCoarsest;
    std::uint32_t key = kCoarsest;
  };
  [[nodiscard]] Pair choose(std::uint32_t least, double budget) const noexcept {
    constexpr double kKeyShare = 0.4;  // a keyframe takes at most this share of the bucket
    const double others = static_cast<double>(frames_per_second_) - keys_per_second_;
    for (std::uint32_t other = least; other <= kCoarsest; ++other) {
      std::uint32_t key = std::max(other > kKeyFiner ? other - kKeyFiner : 0U, least);
      while (key < kCoarsest && predict(kKey, key) > capacity_ * kKeyShare) {
        ++key;
      }
      const double second = (keys_per_second_ * predict(kKey, key)) + (others * predict(kOther, other));
      if (second <= budget) {
        return Pair{.other = other, .key = key};
      }
    }
    return Pair{};
  }

  void fill(double bits) noexcept {
    constexpr double kRecentFrames = 8.0;
    constexpr double kAim = 0.9;  // of the ceiling, for the next second
    level_ = std::clamp(level_ + bits - per_frame_, 0.0, capacity_);
    recent_ += (bits - recent_) / kRecentFrames;  // the last few slots' bits, smoothed
    ++frame_;
    const bool full = level_ * 2 > capacity_;        // past half full
    const bool fuller = level_ * 4 > capacity_ * 3;  // past three quarters
    const bool over_rate = recent_ > per_frame_;     // and still filling
    // Taken over when the bucket is half full - or a quarter full and the last frames a
    // quarter over their share: the picture has got heavier, not one keyframe come.
    constexpr double kRunningOver = 1.25;
    const bool heavier = level_ * 4 > capacity_ && recent_ > per_frame_ * kRunningOver;
    if ((full || heavier) && qp_ == 0) {
      base_ = own_ != 0 ? own_ : kFallbackBase;
      qp_ = base_;
      key_qp_ = base_;
      ++figures_.episodes;
    }
    if (qp_ != 0) {
      // What the next second may spend: the ceiling's share, less half of what the bucket
      // holds beyond a quarter (paid back over two seconds).
      const double budget = (capacity_ * kAim) - (std::max(level_ - (capacity_ / 4), 0.0) / 2);
      const Pair wanted = choose(base_, budget);
      const std::uint32_t step_every = std::max<std::uint32_t>(frames_per_second_ / 4, 1);
      if (wanted.other > qp_ || wanted.key > key_qp_) {
        qp_ = std::max(qp_, wanted.other);  // coarser at once
        key_qp_ = std::max(key_qp_, wanted.key);
      } else if (level_ * 4 < capacity_ && frame_ % step_every == 0) {
        // Finer, a step at a time, the bucket low.
        qp_ = std::max(qp_ - (wanted.other < qp_ ? 1U : 0U), base_);
        key_qp_ = std::max(key_qp_ - (wanted.key < key_qp_ ? 1U : 0U), std::min(base_, wanted.key));
      }
    }
    figures_.highest = std::max({figures_.highest, qp_, key_qp_});
    // The call for help: at the coarsest quantiser and still filling, for a second.
    over_at_coarsest_ = qp_ == kCoarsest && fuller && over_rate ? over_at_coarsest_ + 1 : 0;
    if (!helping_ && over_at_coarsest_ >= frames_per_second_) {
      helping_ = true;
      ++figures_.help_episodes;
    }
    empty_for_ = level_ <= 0.0 ? empty_for_ + 1 : 0;
    if (helping_ && empty_for_ >= frames_per_second_ * 3) {
      helping_ = false;
    }
  }

  double per_frame_;
  double capacity_;
  double level_ = 0.0;
  double recent_ = 0.0;  // bits a slot, over the last few
  std::array<Model, 2> models_{};
  std::uint64_t frame_ = 0;
  Figures figures_;
  std::uint32_t frames_per_second_;
  double keys_per_second_;
  std::uint32_t own_ = 0;     // the encoder's own quantiser, last seen while left to itself
  std::uint32_t base_ = 0;    // where it was taken over
  std::uint32_t qp_ = 0;      // the predicted frames' quantiser; 0: the encoder's own
  std::uint32_t key_qp_ = 0;  // the keyframes'
  std::uint32_t over_at_coarsest_ = 0;
  std::uint32_t empty_for_ = 0;
  bool helping_ = false;
  bool alternate_ = false;
};

}  // namespace foc::video
