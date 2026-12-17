// The rate guard (core/video/encode/rate_guard.h): a picture stream in quality mode kept
// under its ceiling by a quantiser a frame - by a model of each kind of frame, learned as
// they come out - and every other picture held when even the coarsest is not enough.
//
// Against a model encoder made to be awkward: a frame's bits halve every 4.5 steps of
// quantiser below 30 and every 2.5 above (as measured on this PC, tests/
// test_encoder_qp.cpp - not the 6 of the rule of thumb, nor one figure), a keyframe weighs
// fifteen predicted frames (the user's 2160p stream) and comes every two seconds; or - an
// encoder that does not take a quantiser - frames that stay what they are. And set beside
// what the guard did before it had a model (0.0.76: a step every two frames while over),
// for how soon it settles and how far it overshoots.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <optional>

#include "core/video/encode/rate_guard.h"
#include "testing.h"

namespace {

using foc::video::RateGuard;

constexpr std::uint32_t kCeilingKbps = 32000;
constexpr std::uint32_t kRate = 60;
constexpr std::uint32_t kKeyEvery = 120;                        // slots: two seconds
constexpr std::uint32_t kOwn = 20;                              // the encoder's own quantiser
constexpr double kShare = kCeilingKbps * 1000.0 / 8.0 / kRate;  // bytes the ceiling allows a slot
constexpr double kKeyWeight = 15.0;

// log2 of how much lighter a frame is at `qp` than at the encoder's own.
double lighter(std::uint32_t qp) {
  constexpr std::uint32_t kKnee = 30;
  constexpr double kBelow = 4.5;
  constexpr double kAbove = 2.5;
  double halvings = 0.0;
  for (std::uint32_t step = kOwn; step < qp; ++step) {
    halvings += 1.0 / (step < kKnee ? kBelow : kAbove);
  }
  return halvings;
}

// A picture that at the encoder's own quantiser averages `times` the ceiling, keyframes
// included: its predicted frames' bytes at `qp`, and its keyframes'.
double frame_bytes(double times, std::uint32_t qp, bool key, bool takes_quantiser) {
  // times * share * kKeyEvery = p * (kKeyEvery - 1 + kKeyWeight)
  const double predicted = times * kShare * kKeyEvery / (kKeyEvery - 1 + kKeyWeight);
  const double at_own = key ? predicted * kKeyWeight : predicted;
  if (!takes_quantiser || qp == 0) {
    return at_own;
  }
  return at_own * std::exp2(-lighter(qp));
}

// The guard as it was before it had a model (0.0.76), for comparison: a step every two
// frames while over, down a step a quarter second once empty.
class Stepper {
 public:
  void came_out(double bytes, std::uint32_t qp) {
    constexpr double kBits = 8.0;
    if (qp_ == 0) {
      own_ = qp;
    }
    level_ = std::clamp(level_ + (bytes * kBits) - per_frame_, 0.0, capacity_);
    recent_ += ((bytes * kBits) - recent_) / 8.0;
    ++frame_;
    const bool full = level_ * 2 > capacity_;
    if (full && qp_ == 0) {
      base_ = own_;
      qp_ = base_ + 2;
    } else if (full && recent_ > per_frame_ && frame_ % 2 == 0 && qp_ != 0 && qp_ < RateGuard::kCoarsest) {
      ++qp_;
    } else if (level_ <= 0.0 && qp_ > base_ && frame_ % (kRate / 4) == 0) {
      --qp_;
    }
  }
  [[nodiscard]] std::uint32_t next(bool /*key*/) const { return qp_; }

 private:
  double per_frame_ = kShare * 8.0;
  double capacity_ = kCeilingKbps * 1000.0;
  double level_ = 0.0;
  double recent_ = 0.0;
  std::uint64_t frame_ = 0;
  std::uint32_t own_ = 0;
  std::uint32_t base_ = 0;
  std::uint32_t qp_ = 0;
};

struct Phase {
  double times = 1.0;  // the picture's weight at the encoder's own quantiser, in ceilings
  double seconds = 1.0;
};

struct Outcome {
  double tail_rate = 0.0;          // bytes a slot over the last `tail` seconds, in ceiling shares
  double peak_fill = 0.0;          // the bucket's highest, of its capacity
  std::uint32_t settle_slots = 0;  // from first steering until a frame is within its share
  double heaviest_key = 0.0;       // the heaviest keyframe after steering began, of the bucket
  std::uint32_t reversals = 0;     // quantiser direction changes over the last `tail` seconds
  std::uint32_t last_qp = 0;
};

// What a run comes to, slot by slot.
class Recorder {
 public:
  Recorder(double total_seconds, double tail)
      : tail_from_(static_cast<std::uint32_t>((total_seconds - tail) * kRate)),
        slots_(static_cast<std::uint32_t>(total_seconds * kRate)) {}

  void slot(std::uint32_t at, double bytes, std::uint32_t qp, bool key, bool steering) {
    constexpr double kBits = 8.0;
    level_ = std::clamp(level_ + (bytes * kBits) - (kShare * kBits), 0.0, kCapacity);
    outcome_.peak_fill = std::max(outcome_.peak_fill, level_ / kCapacity);
    window_ += bytes - last_second_.at(at % kRate);
    last_second_.at(at % kRate) = bytes;
    if (!began_ && steering) {
      began_ = at;
    }
    // Settled: the first frame after the guard took over that is within its share (a
    // predicted frame: a keyframe is always over).
    if (began_ && outcome_.settle_slots == 0 && at > *began_ && !key && bytes > 0.0 && bytes <= kShare) {
      outcome_.settle_slots = at - *began_;
    }
    if (began_ && key && qp != 0) {  // (a keyframe the guard chose the quantiser of)
      outcome_.heaviest_key = std::max(outcome_.heaviest_key, bytes * kBits / kCapacity);
    }
    if (at >= tail_from_) {
      tail_bytes_ += bytes;
      turn(qp);
    }
    previous_qp_ = qp;
    outcome_.last_qp = qp;
  }

  [[nodiscard]] Outcome outcome() const {
    Outcome done = outcome_;
    done.tail_rate = tail_bytes_ / (static_cast<double>(slots_ - tail_from_) * kShare);
    return done;
  }

 private:
  static constexpr double kCapacity = kCeilingKbps * 1000.0;

  // A change of direction of the quantiser (up after down, or down after up).
  void turn(std::uint32_t qp) {
    int direction = 0;
    if (qp > previous_qp_) {
      direction = 1;
    } else if (qp < previous_qp_) {
      direction = -1;
    }
    if (direction != 0 && previous_direction_ != 0 && direction != previous_direction_) {
      ++outcome_.reversals;
    }
    if (direction != 0) {
      previous_direction_ = direction;
    }
  }

  Outcome outcome_;
  std::array<double, kRate> last_second_{};
  std::optional<std::uint32_t> began_;
  double level_ = 0.0;
  double window_ = 0.0;
  double tail_bytes_ = 0.0;
  std::uint32_t tail_from_;
  std::uint32_t slots_;
  std::uint32_t previous_qp_ = 0;
  int previous_direction_ = 0;
};

// Plays `phases` through a guard: `next` gives a slot's quantiser, `came_out` tells it
// the frame, `steering` says whether it has taken over.
template <typename Steering, typename Hold, typename Next, typename CameOut>
Outcome play(const std::initializer_list<Phase>& phases, double tail, bool takes_quantiser, Steering steering,
             Hold hold, Next next, CameOut came_out) {
  double total_seconds = 0.0;
  for (const Phase& phase : phases) {
    total_seconds += phase.seconds;
  }
  Recorder recorder(total_seconds, tail);
  std::uint32_t slot = 0;
  for (const Phase& phase : phases) {
    const auto phase_slots = static_cast<std::uint32_t>(phase.seconds * kRate);
    for (std::uint32_t at = 0; at < phase_slots; ++at, ++slot) {
      const bool key = slot % kKeyEvery == 0;
      if (!key && hold()) {  // held for weight: no frame, the slot passes
        recorder.slot(slot, 0.0, next(false), false, steering());
        continue;
      }
      const std::uint32_t qp = next(key);
      const double bytes = frame_bytes(phase.times, qp, key, takes_quantiser);
      came_out(bytes, qp != 0 ? qp : kOwn, key);
      recorder.slot(slot, bytes, qp, key, steering());
    }
  }
  return recorder.outcome();
}

Outcome with_model(const std::initializer_list<Phase>& phases, double tail, bool takes_quantiser = true,
                   RateGuard* kept = nullptr) {
  RateGuard local(kCeilingKbps, kRate, kKeyEvery / kRate);
  RateGuard& guard = kept != nullptr ? *kept : local;
  return play(
      phases, tail, takes_quantiser, [&guard] { return guard.steering(); },
      [&guard] {
        if (guard.hold_for_weight()) {
          guard.held();
          return true;
        }
        return false;
      },
      [&guard](bool key) { return guard.next_quantiser(key); },
      [&guard](double bytes, std::uint32_t qp, bool key) {
        guard.came_out(static_cast<std::uint64_t>(bytes), qp, key);
      });
}

Outcome with_steps(const std::initializer_list<Phase>& phases, double tail) {
  Stepper stepper;
  return play(
      phases, tail, true, [&stepper] { return stepper.next(false) != 0; }, [] { return false; },
      [&stepper](bool key) { return stepper.next(key); },
      [&stepper](double bytes, std::uint32_t qp, bool /*key*/) { stepper.came_out(bytes, qp); });
}

FOC_TEST(rate_guard_leaves_a_stream_that_fits_alone) {
  RateGuard guard(kCeilingKbps, kRate, kKeyEvery / kRate);
  const Outcome fits = with_model({{.times = 0.85, .seconds = 30}}, 10, true, &guard);
  FOC_CHECK(!guard.steering() && !guard.helping());
  FOC_CHECK(guard.figures().episodes == 0 && guard.figures().held == 0);
  FOC_CHECK(fits.tail_rate > 0.8 && fits.tail_rate < 0.9);
}

FOC_TEST(rate_guard_settles_a_heavy_picture_fast_and_under_its_ceiling) {
  // The user's case: two and a half times the ceiling, keyframes and all.
  RateGuard guard(kCeilingKbps, kRate, kKeyEvery / kRate);
  const Outcome model = with_model({{.times = 2.5, .seconds = 20}}, 10, true, &guard);
  const Outcome steps = with_steps({{.times = 2.5, .seconds = 20}}, 10);
  std::cout << "  2.5 times the ceiling: model settles in " << model.settle_slots << " frames, bucket to "
            << model.peak_fill * 100 << " %, keyframes at most " << model.heaviest_key * 100
            << " % of it, last ten seconds " << model.tail_rate * 100 << " % of the ceiling, QP "
            << model.last_qp << "; stepping: " << steps.settle_slots << " frames, " << steps.peak_fill * 100
            << " %, " << steps.tail_rate * 100 << " %\n";
  FOC_CHECK(guard.steering() && !guard.helping() && guard.figures().episodes == 1);
  FOC_CHECK(model.tail_rate <= 1.0 && model.tail_rate >= 0.6);  // under, and not starved
  FOC_CHECK(model.heaviest_key <= 0.45);                        // no keyframe takes the bucket
  FOC_CHECK(model.settle_slots != 0 && model.settle_slots <= steps.settle_slots);
  FOC_CHECK(model.peak_fill <= steps.peak_fill);
}

FOC_TEST(rate_guard_follows_a_picture_that_gets_heavier_and_lighter) {
  // Light, then three times the ceiling, then light again: up at once, down step by step
  // to where it took over, without hunting.
  RateGuard guard(kCeilingKbps, kRate, kKeyEvery / kRate);
  const Outcome model = with_model(
      {{.times = 0.5, .seconds = 10}, {.times = 3.0, .seconds = 10}, {.times = 0.5, .seconds = 30}}, 10, true,
      &guard);
  const Outcome steps = with_steps(
      {{.times = 0.5, .seconds = 10}, {.times = 3.0, .seconds = 10}, {.times = 0.5, .seconds = 30}}, 10);
  std::cout << "  light, three times, light: model - bucket to " << model.peak_fill * 100 << " %, settled in "
            << model.settle_slots << " frames, QP back to " << model.last_qp << ", " << model.reversals
            << " turns in the last ten seconds; stepping - bucket to " << steps.peak_fill * 100
            << " %, settled in " << steps.settle_slots << " frames\n";
  FOC_CHECK(model.peak_fill < 1.0);
  FOC_CHECK(model.peak_fill <= steps.peak_fill && model.settle_slots <= steps.settle_slots);
  FOC_CHECK(model.last_qp == kOwn);
  FOC_CHECK(model.reversals <= 1);
  FOC_CHECK(guard.figures().held == 0);
}

FOC_TEST(rate_guard_calls_for_help_only_when_the_quantiser_cannot_do_it) {
  // An encoder that does not take a quantiser: the guard goes to the coarsest, finds the
  // stream still over, and holds every other picture.
  RateGuard guard(kCeilingKbps, kRate, kKeyEvery / kRate);
  (void)with_model({{.times = 1.5, .seconds = 15}}, 5, false, &guard);
  FOC_CHECK(guard.figures().highest == RateGuard::kCoarsest);
  FOC_CHECK(guard.figures().help_episodes >= 1 && guard.figures().held > 0);
  // A picture beyond any quantiser and beyond holding: help all along.
  RateGuard hopeless(kCeilingKbps, kRate, kKeyEvery / kRate);
  (void)with_model({{.times = 5.0, .seconds = 15}}, 5, false, &hopeless);
  FOC_CHECK(hopeless.helping());
}

FOC_TEST(rate_guard_does_not_call_for_help_when_the_quantiser_is_enough) {
  // Ten times the ceiling, an encoder that takes a quantiser: well short of the coarsest.
  RateGuard guard(kCeilingKbps, kRate, kKeyEvery / kRate);
  const Outcome ten = with_model({{.times = 10.0, .seconds = 20}}, 5, true, &guard);
  FOC_CHECK(guard.figures().help_episodes == 0 && guard.figures().held == 0);
  FOC_CHECK(guard.next_quantiser() < RateGuard::kCoarsest);
  FOC_CHECK(ten.tail_rate <= 1.0);
}

}  // namespace
