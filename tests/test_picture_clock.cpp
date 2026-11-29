// The picture clock's rules, driven by simulated time: the sound arrives as the
// output gives it (bursts at a stream's start, then steady), and the clock decides
// which frames may be made. See core/video/stream/picture_clock.h.
#include <algorithm>
#include <cmath>
#include <cstdint>

#include "core/video/stream/picture_clock.h"
#include "testing.h"

namespace {

using foc::video::PictureClock;

constexpr std::uint32_t kRate = 60;
constexpr double kTick = 0.004;  // the pipeline looks about this often

// Runs the clock from `from` to `to` (seconds) with the sound's head given by
// `head_at(t)` (in seconds of sound), making every frame allowed. Returns the
// largest jump of the position between two looks, and counts catch-ups.
struct Run {
  double largest_step = 0.0;
  int catch_ups = 0;
  std::uint64_t made = 0;
  double last_position = 0.0;
};

template <typename HeadAt>
Run run(PictureClock& clock, double from, double to, HeadAt head_at, std::uint64_t made = 0) {
  Run result;
  result.made = made;
  double previous = clock.position(from);
  const auto looks = static_cast<int>((to - from) / kTick);
  for (int look = 0; look <= looks; ++look) {
    const double now = from + (look * kTick);
    const auto head = static_cast<std::uint64_t>(head_at(now) * kRate);
    const PictureClock::Step step = clock.step(now, head, result.made);
    result.catch_ups += step.catching_up ? 1 : 0;
    result.largest_step = std::max(result.largest_step, step.position - previous);
    previous = step.position;
    result.made = std::max(result.made, step.until);
    FOC_CHECK(step.until <= head);  // never a frame for sound that has not arrived
  }
  result.last_position = previous;
  return result;
}

// Sound arriving at real time: the picture follows half a second behind it, at real
// time, without ever jumping.
FOC_TEST(picture_clock_follows_steady_sound_at_real_time) {
  PictureClock clock(kRate);
  clock.begin(0.0, false);
  const auto steady = [](double now) { return now; };
  const auto result = run(clock, 0.0, 30.0, steady);
  FOC_CHECK(result.catch_ups == 0);
  FOC_CHECK(result.largest_step < 0.01);  // smooth: no step bigger than a look's worth
  const double behind = 30.0 - result.last_position;
  FOC_CHECK(behind > 0.4 && behind < 0.6);
}

// No frame is ever allowed for a moment whose sound has not arrived, however far the
// clock has run.
FOC_TEST(picture_clock_never_makes_frames_ahead_of_the_sound) {
  PictureClock clock(kRate);
  clock.begin(0.0, false);
  const auto nothing_yet = [](double now) { return now < 1.5 ? 0.0 : now - 1.5; };
  const auto result = run(clock, 0.0, 5.0, nothing_yet);
  FOC_CHECK(result.made <= static_cast<std::uint64_t>(3.5 * kRate));
}

// The next song: its sound arrives in a burst (2 s at once, then 3 s more over the
// next second while the output builds its lead), but the picture does not chase it -
// no jump, no visible speed-up - since the device plays it only later.
FOC_TEST(picture_clock_does_not_chase_the_next_songs_burst) {
  PictureClock clock(kRate);
  clock.begin(0.0, true);
  const auto burst = [](double now) { return now < 1.0 ? 2.0 + (3.0 * now) : 5.0 + (now - 1.0); };
  const auto result = run(clock, 0.0, 20.0, burst);
  FOC_CHECK(result.catch_ups == 0);
  FOC_CHECK(result.largest_step < 0.01);
  FOC_CHECK(clock.speed() <= 1.02 + 1e-9);
}

// A cold start, as of 0.0.45: the first stream chases the start's burst - it jumps
// once it is more than 1.5 s behind. Recorded so that the change to come (frames on
// demand: no jump, no frozen picture) shows up here.
FOC_TEST(picture_clock_cold_start_chases_the_burst) {
  PictureClock clock(kRate);
  clock.begin(0.0, false);
  const auto burst = [](double now) { return now < 1.0 ? 2.0 + (3.0 * now) : 5.0 + (now - 1.0); };
  const auto result = run(clock, 0.0, 20.0, burst);
  FOC_CHECK(result.catch_ups > 0);
}

}  // namespace
