// The pages' values held and wheeled (core/pages/value_input.h): a held button's steps over time; the
// wheel a value's only once the pointer has settled on it, never while the page scrolls past.
#include <cstdint>

#include "core/pages/value_input.h"
#include "testing.h"

namespace {

using foc::pages::kFasterAfterMs;
using foc::pages::kFasterSteps;
using foc::pages::kHoldDelayMs;
using foc::pages::kNotch;
using foc::pages::kSettleMs;
using foc::pages::repeat_steps;
using foc::pages::WheelSettle;

FOC_TEST(value_held_steps_after_a_delay_then_faster) {
  FOC_CHECK(repeat_steps(0) == 0 && repeat_steps(kHoldDelayMs - 1) == 0);
  FOC_CHECK(repeat_steps(kHoldDelayMs) == 1 && repeat_steps(kFasterAfterMs - 1) == 1);
  FOC_CHECK(repeat_steps(kFasterAfterMs) == kFasterSteps && repeat_steps(60'000) == kFasterSteps);
}

FOC_TEST(value_wheel_only_once_settled) {
  WheelSettle wheel;
  std::uint64_t now = 1'000;
  wheel.moved(100, 200, now);
  // Just arrived: the page's.
  FOC_CHECK(!wheel.settled(now + kSettleMs - 1) && !wheel.turn(kNotch, now + kSettleMs - 1).taken);
  // Rested (a pixel or two of shake is rest): the value's, a step a notch, up adding.
  wheel.moved(102, 199, now + 200);
  now += kSettleMs;
  FOC_CHECK(wheel.settled(now));
  const WheelSettle::Turn up = wheel.turn(kNotch, now);
  FOC_CHECK(up.taken && up.steps == 1);
  const WheelSettle::Turn down = wheel.turn(-2 * kNotch, now + 10);
  FOC_CHECK(down.taken && down.steps == -2);
  // Kept while the wheel goes on, however soon.
  FOC_CHECK(wheel.turn(kNotch, now + 20).taken);
  // A touchpad's small turns add up to a step.
  const WheelSettle::Turn part = wheel.turn(kNotch / 2, now + 30);
  FOC_CHECK(part.taken && part.steps == 0 && wheel.turn(kNotch / 2, now + 40).steps == 1);
  // Moved on: the page's again until it settles anew.
  wheel.moved(140, 200, now + 50);
  FOC_CHECK(!wheel.turn(kNotch, now + 60).taken && wheel.turn(kNotch, now + 50 + kSettleMs).taken);
}

FOC_TEST(value_wheel_never_while_the_page_scrolls_past) {
  // The pointer still, the page scrolling under it (a long wheel, a touchpad's glide): every turn the
  // page's, however long - until it has stopped for the settling time.
  WheelSettle wheel;
  std::uint64_t now = 5'000;
  wheel.moved(300, 300, now);
  for (int turn = 0; turn < 40; ++turn) {
    now += 50;
    FOC_CHECK(!wheel.turn(-kNotch, now).taken);
    wheel.scrolled(now);
  }
  FOC_CHECK(!wheel.settled(now + kSettleMs - 1) && wheel.settled(now + kSettleMs));
  FOC_CHECK(wheel.turn(kNotch, now + kSettleMs).taken);
}

}  // namespace
