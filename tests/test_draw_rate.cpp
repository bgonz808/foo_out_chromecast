// An even FPS for a slow visualizer (core/video/host/draw_rate.h): the smallest step its drawing
// fits, at once; back up a step only after a calm; none where it may not step.
#include <cstdint>

#include "core/video/host/draw_rate.h"
#include "testing.h"

namespace {

using foc::video::DrawRate;

constexpr double kFrameUs = 1'000'000.0 / 60.0;

// Seconds of the same drawing time; the step after them.
std::uint32_t seconds(DrawRate& rate, std::uint32_t count, double draw_us, bool may = true) {
  std::uint32_t step = rate.step();
  for (std::uint32_t second = 0; second < count; ++second) {
    step = rate.second(draw_us, kFrameUs, may);
  }
  return step;
}

FOC_TEST(a_visualizer_drawing_in_30_ms_gets_a_steady_30) {
  DrawRate rate;
  FOC_CHECK(seconds(rate, DrawRate::kBehindSeconds - 1, 29800.0) == 1U);  // not on a second or two
  FOC_CHECK(seconds(rate, 1, 29800.0) == 2U);  // 29.8 ms (projectM, dense, whole): 30 a second
}

FOC_TEST(the_step_is_the_gentlest_the_seconds_behind_needed_and_never_past_15) {
  DrawRate rate;
  (void)rate.second(200000.0, kFrameUs, true);
  (void)rate.second(40000.0, kFrameUs, true);
  FOC_CHECK(rate.second(200000.0, kFrameUs, true) == 3U);  // 20 a second (the 40 ms second's need)
  DrawRate slowest;
  FOC_CHECK(seconds(slowest, DrawRate::kBehindSeconds, 200000.0) == 4U);  // 15 at the most
}

FOC_TEST(back_up_a_step_only_after_a_calm) {
  DrawRate rate;
  (void)seconds(rate, DrawRate::kBehindSeconds, 40000.0);  // 20 a second
  for (std::uint32_t second = 1; second < DrawRate::kCalmSeconds; ++second) {
    FOC_CHECK(rate.second(10000.0, kFrameUs, true) == 3U);  // fits every frame now - but not yet
  }
  FOC_CHECK(rate.second(10000.0, kFrameUs, true) == 2U);  // one step up, not all the way
}

FOC_TEST(where_it_may_not_step_it_holds_and_a_calm_still_releases) {
  DrawRate rate;
  FOC_CHECK(seconds(rate, DrawRate::kBehindSeconds, 40000.0, false) == 1U);  // may not: no step taken
  (void)seconds(rate, DrawRate::kBehindSeconds, 40000.0);                    // 20 a second
  FOC_CHECK(seconds(rate, 5, 40000.0, false) == 3U);                         // held, not dropped
  FOC_CHECK(seconds(rate, DrawRate::kCalmSeconds, 10000.0, false) == 2U);    // a calm releases a step
}

}  // namespace
