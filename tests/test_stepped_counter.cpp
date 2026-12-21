#include "core/video/host/stepped_counter.h"

#include <cstdint>

#include "testing.h"

namespace {

using foc::video::SteppedCounter;

constexpr std::int64_t kPerSecond = 10'000'000;  // as QueryPerformanceCounter counts here

FOC_TEST(stepped_counter_is_the_real_one_until_stepped) {
  const SteppedCounter counter;
  FOC_CHECK(counter.real());
  FOC_CHECK(!counter.stepped());
  FOC_CHECK(counter.at(123) == 123);
  FOC_CHECK(counter.at(987'654'321) == 987'654'321);
}

FOC_TEST(stepped_counter_stands_at_each_step_whatever_the_real_one_does) {
  SteppedCounter counter;
  constexpr std::int64_t kNow = 5'000'000;
  constexpr double kStart = 10.0;
  counter.step(kStart, kNow, kPerSecond);  // the first step: it stands where it was
  FOC_CHECK(counter.stepped());
  FOC_CHECK(!counter.real());
  FOC_CHECK(counter.at(kNow) == kNow);
  FOC_CHECK(counter.at(kNow + kPerSecond) == kNow);  // a real second later: still there
  // A frame on at 60 a second: a sixtieth of a second further, however long it took.
  constexpr double kFrame = 1.0 / 60.0;
  counter.step(kStart + kFrame, kNow + 1, kPerSecond);
  FOC_CHECK(counter.at(kNow + (2 * kPerSecond)) == kNow + 166'667);
  // Frame 600: ten seconds of stream time, with no drift from adding sixtieths.
  constexpr int kFrames = 600;
  counter.step(kStart + (kFrames * kFrame), kNow + 2, kPerSecond);
  FOC_CHECK(counter.at(0) == kNow + (10 * kPerSecond));
}

FOC_TEST(stepped_counter_never_goes_back) {
  SteppedCounter counter;
  counter.step(100.0, 0, kPerSecond);
  counter.step(101.0, 0, kPerSecond);
  FOC_CHECK(counter.at(0) == kPerSecond);
  // A new stream starts at 0: the counter stays, and counts on from there.
  counter.step(0.0, 0, kPerSecond);
  FOC_CHECK(counter.at(0) == kPerSecond);
  counter.step(0.5, 0, kPerSecond);
  FOC_CHECK(counter.at(0) == kPerSecond + (kPerSecond / 2));
  // The same time again: it stands.
  counter.step(0.5, 0, kPerSecond);
  FOC_CHECK(counter.at(0) == kPerSecond + (kPerSecond / 2));
}

FOC_TEST(stepped_counter_runs_on_from_where_it_stands) {
  SteppedCounter counter;
  constexpr std::int64_t kNow = 1'000;
  counter.step(0.0, kNow, kPerSecond);
  counter.step(3.0, kNow, kPerSecond);  // three seconds ahead of the real counter, at once
  constexpr std::int64_t kLater = kNow + 500;
  counter.run(kLater);
  FOC_CHECK(!counter.stepped());
  FOC_CHECK(!counter.real());                                // (ahead of the real one from now on)
  FOC_CHECK(counter.at(kLater) == kNow + (3 * kPerSecond));  // no jump
  FOC_CHECK(counter.at(kLater + 250) == kNow + (3 * kPerSecond) + 250);  // and it runs
  // Slower than real time: behind the real counter afterwards, still without a jump.
  SteppedCounter slow;
  slow.step(0.0, 0, kPerSecond);
  slow.step(1.0, 0, kPerSecond);
  slow.run(5 * kPerSecond);
  FOC_CHECK(slow.at(5 * kPerSecond) == kPerSecond);
  FOC_CHECK(slow.at(6 * kPerSecond) == 2 * kPerSecond);
  // Stepped again later: from where it is then.
  slow.step(50.0, 6 * kPerSecond, kPerSecond);
  FOC_CHECK(slow.at(9 * kPerSecond) == 2 * kPerSecond);
  slow.step(50.25, 0, kPerSecond);
  FOC_CHECK(slow.at(0) == (2 * kPerSecond) + (kPerSecond / 4));
}

// Frames on demand: time let pass while it stands goes no further than the next frame's
// time, and the next step takes it on from there - nothing is added up (2026-12-20).
FOC_TEST(stepped_counter_lets_time_pass_up_to_the_next_frame) {
  SteppedCounter counter;
  constexpr std::int64_t kFrame = kPerSecond / 30;  // 333'333 counts
  counter.let_pass(1'000);                          // not stepped: nothing
  FOC_CHECK(counter.at(5) == 5);
  counter.step(0.0, 0, kPerSecond, kFrame);
  counter.let_pass(170'000);  // 17 ms
  FOC_CHECK(counter.at(0) == 170'000);
  counter.let_pass(170'000);  // to the next frame's time, no further
  FOC_CHECK(counter.at(0) == kFrame);
  counter.let_pass(1);
  FOC_CHECK(counter.at(0) == kFrame);
  counter.let_pass(-5);  // never back
  FOC_CHECK(counter.at(0) == kFrame);
  // The next frame: where it would have been anyway.
  counter.step(1.0 / 30.0, 0, kPerSecond, kFrame);
  FOC_CHECK(counter.at(0) == 333'333);
  counter.step(2.0 / 30.0, 0, kPerSecond, kFrame);
  FOC_CHECK(counter.at(0) == 666'667);
  // Stepped without a frame given: nothing passes.
  SteppedCounter still;
  still.step(0.0, 0, kPerSecond);
  still.let_pass(1'000);
  FOC_CHECK(still.at(0) == 0);
}

// A pause waits in vain only once the counter was read at the next frame's time and it
// pauses still: what it waits for comes after that frame. Reaching the limit is not it, nor
// standing there unread (one that does not read the counter is not waiting for it); the
// next step begins again.
FOC_TEST(stepped_counter_tells_a_wait_in_vain_only_after_a_look_at_the_limit) {
  SteppedCounter counter;
  constexpr std::int64_t kFrame = kPerSecond / 60;
  counter.step(0.0, 0, kPerSecond, kFrame);
  FOC_CHECK(!counter.let_pass(100'000));            // part of the way
  FOC_CHECK(counter.at(0) == 100'000);              // read short of the limit: not seen there
  FOC_CHECK(!counter.let_pass(100'000));            // reaches the limit
  FOC_CHECK(!counter.let_pass(100'000));            // at it, but not read there since
  FOC_CHECK(counter.at(0) == kFrame);               // read at the limit...
  FOC_CHECK(counter.let_pass(10'000));              // ...and pauses still: in vain
  FOC_CHECK(counter.let_pass(0));                   // (a wait of 0 too)
  counter.step(1.0 / 60.0, 0, kPerSecond, kFrame);  // the next ask
  const std::int64_t stands = counter.at(0);
  FOC_CHECK(!counter.let_pass(10'000));
  FOC_CHECK(counter.at(0) == stands + 10'000);
  FOC_CHECK(!counter.let_pass(10'000));
}

}  // namespace
