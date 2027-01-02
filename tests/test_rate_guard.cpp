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

// Following a bitrate (RateGuard::follow): a model encoder whose predicted frame weighs
// `at_26` bytes at QP 26 and halves every 4 steps (doubling the other way), a keyframe
// fifteen of them, every two seconds. One new picture in `stride` slots; the rest held.
// `uneven`: the predicted frames differ by up to that share either way, frame by frame.
struct Followed {
  double kbps = 0.0;        // made, over the seconds measured
  std::uint32_t turns = 0;  // changes of direction of the predicted frames' quantiser
  std::uint32_t last_qp = 0;
};
Followed follow_for(RateGuard& guard, double at_26, std::uint32_t seconds, std::uint32_t measured_last,
                    std::uint32_t stride = 1, double uneven = 0.0) {
  constexpr double kHalves = 4.0;
  constexpr double kBase = 26.0;
  Followed out;
  double bytes = 0.0;
  std::uint32_t before = guard.next_quantiser();
  int direction = 0;
  for (std::uint32_t slot = 0; slot < seconds * kRate; ++slot) {
    if (slot % stride != 0) {
      guard.held();
      continue;
    }
    const bool key = slot % kKeyEvery == 0;
    const std::uint32_t qp = guard.next_quantiser(key);
    constexpr std::array<double, 7> kWave{-1.0, 0.4, 1.0, -0.6, 0.0, 0.8, -0.6};  // (sums to none)
    const double differs = key ? 1.0 : 1.0 + (uneven * kWave.at(slot % kWave.size()));
    const double frame = at_26 * differs * (key ? kKeyWeight : 1.0) * std::exp2((kBase - qp) / kHalves);
    guard.came_out(static_cast<std::uint64_t>(frame), qp, key);
    if (slot >= (seconds - measured_last) * kRate) {
      bytes += frame;
      const std::uint32_t now = guard.next_quantiser();
      const int moved = now > before ? 1 : -1;
      if (now != before && direction != 0 && moved != direction) {
        ++out.turns;
      }
      direction = now != before ? moved : direction;
      before = now;
    }
  }
  out.kbps = bytes * 8.0 / 1000.0 / measured_last;
  out.last_qp = guard.next_quantiser();
  return out;
}

FOC_TEST(rate_guard_follows_a_bitrate_from_either_side) {
  constexpr std::uint32_t kTarget = 8000;
  // A picture that at QP 26 makes 4 times the bitrate, and one that makes a fifth of it.
  for (const double times : {4.0, 0.2}) {
    RateGuard guard(kCeilingKbps, kRate, kKeyEvery / kRate);
    guard.follow(kTarget);
    const double at_26 = times * kTarget * 1000.0 / 8.0 / kRate * kKeyEvery / (kKeyEvery - 1 + kKeyWeight);
    const Followed made = follow_for(guard, at_26, 20, 10);
    std::cout << "  following " << kTarget << " kbit/s, a picture " << times
              << " times it at QP 26: " << made.kbps << " kbit/s over the last ten seconds, QP "
              << made.last_qp << ", " << made.turns << " turns\n";
    FOC_CHECK(made.kbps > kTarget * 0.85 && made.kbps < kTarget * 1.1);
    FOC_CHECK(guard.figures().held == 0 && guard.figures().help_episodes == 0);
  }
}

// A stream's first seconds with a picture far heavier than the bitrate (MilkDrop at 2160p60 against
// 20 Mbit/s: ten times it at QP 26, a predicted frame nearly a keyframe's weight), as the encoder
// gives it: frames come out two behind the one being given. What the first frames spend over the
// bitrate is paid back - once, not twice over (0.0.114: 17.9 of 20 Mbit/s in the first four seconds,
// the quantiser kept at its coarsest until all was paid and then let finer a step at a time).
FOC_TEST(rate_guard_pays_a_heavy_start_back_once) {
  constexpr std::uint32_t kTarget = 20000;
  constexpr std::uint32_t kSeconds = 4;
  constexpr std::size_t kBehind = 2;
  constexpr double kTimes = 10.0;
  constexpr double kKeyTimes = 1.1;
  RateGuard guard(kCeilingKbps, kRate, 60);
  guard.follow(kTarget, RateGuard::quantiser_of(70));
  const double at_26 = kTimes * kTarget * 1000.0 / 8.0 / kRate;
  struct Given {
    double bytes;
    std::uint32_t qp;
    bool key;
  };
  std::array<Given, kBehind> waiting{};
  std::array<double, kSeconds> seconds{};
  for (std::uint32_t slot = 0; slot < kSeconds * kRate; ++slot) {
    const bool key = slot == 0;
    const std::uint32_t qp = guard.next_quantiser(key);
    const double frame = at_26 * (key ? kKeyTimes : 1.0) * std::exp2(lighter(26) - lighter(qp));
    seconds.at(slot / kRate) += frame * 8.0 / 1000.0;
    const Given out = waiting.at(slot % kBehind);
    waiting.at(slot % kBehind) = Given{.bytes = frame, .qp = qp, .key = key};
    if (slot >= kBehind) {
      guard.came_out(static_cast<std::uint64_t>(out.bytes), out.qp, out.key);
    }
  }
  const double all = (seconds.at(0) + seconds.at(1) + seconds.at(2) + seconds.at(3)) / kSeconds;
  std::cout << "  a heavy start: " << seconds.at(0) << ", " << seconds.at(1) << ", " << seconds.at(2) << ", "
            << seconds.at(3) << " kbit/s in its first four seconds (" << all << " of " << kTarget << ")\n";
  FOC_CHECK(all > kTarget * 0.95 && all < kTarget * 1.05);
  FOC_CHECK(seconds.at(2) > kTarget * 0.9 && seconds.at(3) > kTarget * 0.9);
}

// A cast's first frames, a bitrate followed: a few go in before the first comes out to say what
// one weighs (here three). A heavy picture's are kept small until then - its first second stays
// near the bitrate, not at several times it - and a light picture is at its quality's quantiser as
// soon as the first has come out.
FOC_TEST(rate_guard_starts_a_heavy_picture_small_and_a_light_one_at_its_quality) {
  constexpr std::uint32_t kTarget = 20000;
  constexpr std::size_t kBehind = 3;
  const std::uint32_t at = RateGuard::quantiser_of(70);
  struct Given {
    double bytes;
    std::uint32_t qp;
    bool key;
  };
  // (At QP 26 a predicted frame a third of the bitrate's second, or a three-hundredth of it.)
  for (const double share : {1.0 / 3.0, 1.0 / 300.0}) {
    RateGuard guard(kCeilingKbps, kRate, 60);
    guard.follow(kTarget, at);
    const double at_26 = share * kTarget * 1000.0 / 8.0;
    std::array<Given, kBehind> waiting{};
    double first_second = 0.0;
    std::uint32_t at_quality_from = kRate;
    for (std::uint32_t slot = 0; slot < kRate; ++slot) {
      const bool key = slot == 0;
      const std::uint32_t qp = guard.next_quantiser(key);
      if (!key && qp == at) {
        at_quality_from = std::min(at_quality_from, slot);
      }
      const double frame = at_26 * (key ? 2.0 : 1.0) * std::exp2(lighter(26) - lighter(qp));
      first_second += frame * 8.0 / 1000.0;
      const Given out = waiting.at(slot % kBehind);
      waiting.at(slot % kBehind) = Given{.bytes = frame, .qp = qp, .key = key};
      if (slot >= kBehind) {
        guard.came_out(static_cast<std::uint64_t>(out.bytes), out.qp, out.key);
      }
    }
    std::cout << "  a first second, a frame at QP 26 weighing " << share * kTarget
              << " kbit: " << first_second << " kbit/s of " << kTarget << ", at QP " << at << " from frame "
              << at_quality_from << "\n";
    if (share > 0.1) {
      FOC_CHECK(first_second < kTarget * 1.5);
    } else {
      FOC_CHECK(at_quality_from <= kBehind + 2);
    }
  }
}

// A visualizer that draws fewer pictures than the stream has frames (every second slot, every third:
// the others held, which cost nothing): the bitrate is still made, by the pictures that come.
FOC_TEST(rate_guard_follows_a_bitrate_with_pictures_held) {
  constexpr std::uint32_t kTarget = 8000;
  for (const std::uint32_t stride : {2U, 3U}) {
    RateGuard guard(kCeilingKbps, kRate, kKeyEvery / kRate);
    guard.follow(kTarget);
    const double at_26 = 8.0 * kTarget * 1000.0 / 8.0 / kRate * kKeyEvery / (kKeyEvery - 1 + kKeyWeight);
    const Followed made = follow_for(guard, at_26, 20, 10, stride);
    std::cout << "  a new picture every " << stride << " frames: " << made.kbps << " kbit/s of " << kTarget
              << ", QP " << made.last_qp << "\n";
    FOC_CHECK(made.kbps > kTarget * 0.92 && made.kbps < kTarget * 1.05);
    // And when a picture comes in every slot again: its first second is not much over.
    const Followed again = follow_for(guard, at_26, 1, 1);
    const Followed settled = follow_for(guard, at_26, 6, 4);
    std::cout << "    then one every frame: " << again.kbps << " kbit/s in the first second, " << settled.kbps
              << " after\n";
    FOC_CHECK(again.kbps < kTarget * 1.25);
    FOC_CHECK(settled.kbps > kTarget * 0.92 && settled.kbps < kTarget * 1.05);
  }
}

FOC_TEST(rate_guard_follows_a_bitrate_with_frames_that_differ) {
  // Frames up to 40% lighter or heavier than their mean, at 4 times the bitrate at QP 26: the
  // model, which believes the heavier ones first, predicts heavy; the bitrate is still made.
  constexpr std::uint32_t kTarget = 8000;
  RateGuard guard(kCeilingKbps, kRate, kKeyEvery / kRate);
  guard.follow(kTarget);
  const double at_26 = 4.0 * kTarget * 1000.0 / 8.0 / kRate * kKeyEvery / (kKeyEvery - 1 + kKeyWeight);
  const Followed made = follow_for(guard, at_26, 20, 10, 1, 0.4);
  std::cout << "  frames that differ by 40%: " << made.kbps << " kbit/s of " << kTarget << ", QP "
            << made.last_qp << "\n";
  FOC_CHECK(made.kbps > kTarget * 0.92 && made.kbps < kTarget * 1.05);
}

FOC_TEST(rate_guard_follows_a_bitrate_that_is_moved) {
  constexpr std::uint32_t kTarget = 8000;
  RateGuard guard(kCeilingKbps, kRate, kKeyEvery / kRate);
  guard.follow(kTarget);
  const double at_26 = kTarget * 1000.0 / 8.0 / kRate * kKeyEvery / (kKeyEvery - 1 + kKeyWeight);
  (void)follow_for(guard, at_26, 10, 5);
  guard.follow(kTarget / 4);
  const Followed low = follow_for(guard, at_26, 4, 2);
  guard.follow(kTarget);
  const Followed back = follow_for(guard, at_26, 10, 4);
  std::cout << "  moved to a quarter: " << low.kbps << " kbit/s in seconds 3-4; moved back: " << back.kbps
            << " kbit/s in seconds 7-10\n";
  FOC_CHECK(low.kbps < kTarget * 1.15 / 4);
  FOC_CHECK(back.kbps > kTarget * 0.85 && back.kbps < kTarget * 1.15);
}

FOC_TEST(rate_guard_keeps_a_quality_while_the_picture_fits_under_the_bitrate) {
  FOC_CHECK(RateGuard::quantiser_of(100) == 16 && RateGuard::quantiser_of(70) == 25 &&
            RateGuard::quantiser_of(40) == 34 && RateGuard::quantiser_of(0) == 46);
  // A picture that at quality 70's quantiser makes a third of the bitrate: left at it, a third made.
  constexpr std::uint32_t kTarget = 8000;
  const std::uint32_t at = RateGuard::quantiser_of(70);
  RateGuard guard(kCeilingKbps, kRate, kKeyEvery / kRate);
  guard.follow(kTarget, at);
  const double third = kTarget * 1000.0 / 8.0 / kRate * kKeyEvery / (kKeyEvery - 1 + kKeyWeight) / 3.0;
  const double at_26 = third * std::exp2((static_cast<double>(at) - 26.0) / 4.0);
  const Followed light = follow_for(guard, at_26, 10, 5);
  std::cout << "  quality 70 (QP " << at << "), a light picture: " << light.kbps << " kbit/s of " << kTarget
            << ", QP " << light.last_qp << "\n";
  FOC_CHECK(light.last_qp == at);
  FOC_CHECK(light.kbps > kTarget * 0.3 && light.kbps < kTarget * 0.37);
  // The quality raised while it runs: finer, step by step, still under the bitrate.
  guard.follow(kTarget, RateGuard::quantiser_of(100));
  const Followed finer = follow_for(guard, at_26, 10, 5);
  FOC_CHECK(finer.last_qp < at && finer.kbps <= kTarget * 1.02);
  // And lowered: coarser at once.
  guard.follow(kTarget, RateGuard::quantiser_of(40));
  FOC_CHECK(guard.next_quantiser() == RateGuard::quantiser_of(40));
}

FOC_TEST(rate_guard_following_stops_at_its_finest_and_at_the_ceiling) {
  // A picture too light to reach the bitrate: the finest quantiser, not finer.
  RateGuard light(kCeilingKbps, kRate, kKeyEvery / kRate);
  light.follow(8000);
  const Followed still = follow_for(light, 20.0, 10, 5);
  FOC_CHECK(still.last_qp == RateGuard::kFinestFollowed);
  // A bitrate above the ceiling: the ceiling holds.
  RateGuard over(kCeilingKbps, kRate, kKeyEvery / kRate);
  over.follow(kCeilingKbps * 2);
  const double at_26 = kCeilingKbps * 1000.0 / 8.0 / kRate;
  const Followed capped = follow_for(over, at_26, 20, 10);
  std::cout << "  asked twice the ceiling: " << capped.kbps << " kbit/s of " << kCeilingKbps << "\n";
  FOC_CHECK(capped.kbps <= kCeilingKbps);
}

}  // namespace
