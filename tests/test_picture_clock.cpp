// The picture clock's rules, driven by simulated time: the sound arrives as the
// output gives it (bursts at a stream's start, then steady), and the clock decides
// which frames may be made. See core/video/stream/picture_clock.h.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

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
// When a frame will be due: at the clock's speed from its anchor; never while it stands
// still (before the first sound).
// Frames on demand wait for the sound their visualizer reads past their time: frame n
// is drawn at (n + 0.5) / rate and reads up to `reach` beyond. Whatever the reach, the
// last frame allowed has all its sound and the next one would not.
FOC_TEST(frames_on_demand_wait_for_the_sound_they_read) {
  using foc::video::frames_with_their_sound;
  constexpr std::uint64_t kDue = 600;  // 10 s of sound come
  const double head = static_cast<double>(kDue) / kRate;
  for (const double reach : {0.0, 0.023, 0.046, 0.142, 0.4, 0.475, 1.9}) {
    const std::uint64_t until = frames_with_their_sound(kDue, reach, kRate);
    FOC_CHECK(until > 0 && until <= kDue);
    const double last_reaches = ((static_cast<double>(until - 1) + 0.5) / kRate) + reach;
    const double next_reaches = ((static_cast<double>(until) + 0.5) / kRate) + reach;
    FOC_CHECK(last_reaches <= head + 1e-9);  // the last one drawn has all its sound
    FOC_CHECK(next_reaches > head);          // the next would read past it
  }
  FOC_CHECK(frames_with_their_sound(kDue, 0.475, kRate) == 572);  // the Oscilloscope: 0.475 s is 28.5 frames
  FOC_CHECK(frames_with_their_sound(kDue, 0.0, kRate) == kDue);   // reading nothing ahead: every frame
  FOC_CHECK(frames_with_their_sound(10, 0.475, kRate) == 0);      // not yet enough sound for any
  FOC_CHECK(frames_with_their_sound(0, 0.0, kRate) == 0);
  FOC_CHECK(frames_with_their_sound(kDue, -1.0, kRate) == kDue);  // (a reach never counts below 0)
}

FOC_TEST(picture_clock_says_when_a_frame_is_due) {
  PictureClock clock(60);
  clock.begin(100.0, false);
  (void)clock.step(100.0, 0, 0);  // no sound yet: it stands still
  FOC_CHECK(std::isinf(clock.when(1.0)));
  (void)clock.step(100.0, 600, 0);  // ten seconds of sound: it runs
  const double due = clock.when(clock.position(100.0) + 0.5);
  FOC_CHECK(due > 100.0 && due <= 100.5 + 1e-9);  // half a second of stream at speed >= 1
  FOC_CHECK(clock.when(clock.position(100.0) - 1.0) <= 100.0 + 1e-9);  // already passed
}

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

// Before a stream's first sound arrives (seconds after the stream began, at a cast's
// start), the clock waits at the start: the visualizer must never be asked for a
// moment whose sound it does not have - it would draw the same empty picture.
FOC_TEST(picture_clock_waits_for_the_first_sound) {
  PictureClock clock(kRate);
  clock.begin(0.0, false);
  for (int look = 0; look < 500; ++look) {  // 2 s without sound
    const PictureClock::Step step = clock.step(look * kTick, 0, 0);
    FOC_CHECK(step.position <= 1.0 / kRate);
    FOC_CHECK(!step.retold);  // the visualizer's clock is left standing at the start
  }
  FOC_CHECK(clock.position(2.0) <= 1.0 / kRate);
  // Then the sound comes (2 s at once): the clock starts from the beginning, and the
  // visualizer is told so (its own clock stands still until then).
  const PictureClock::Step first = clock.step(2.0, std::uint64_t{2} * kRate, 0);
  FOC_CHECK(first.position <= 1.0 / kRate);
  FOC_CHECK(first.retold);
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

// A cold start: the first stream's sound arrives in a burst, and the device plays
// almost at once. The picture gets close behind the sound by running fast - never by
// jumping (a jump holds one picture over the frames it passes: a slideshow) - and is
// back at real time within a few seconds.
FOC_TEST(picture_clock_cold_start_runs_fast_without_jumping) {
  PictureClock clock(kRate);
  clock.begin(0.0, false);
  const auto burst = [](double now) { return now < 1.0 ? 2.0 + (3.0 * now) : 5.0 + (now - 1.0); };
  const auto start = run(clock, 0.0, 4.0, burst);
  FOC_CHECK(start.catch_ups == 0);
  FOC_CHECK(start.largest_step < 0.05);  // at most 4x real time between two looks
  const auto later = run(clock, 4.0, 20.0, burst, start.made);
  const double behind = (5.0 + 19.0) - later.last_position;
  FOC_CHECK(behind < 1.0);           // close behind the sound
  FOC_CHECK(clock.speed() <= 1.01);  // and at real time again (within 1%)
}

}  // namespace
