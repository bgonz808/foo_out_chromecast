// The stride on demand (core/video/stream/stride_steps.h): raised while the picture falls
// behind, a step lower after a calm (the calm needed doubling when a step fell behind
// again soon), and halved once the encoder is quick again - a hold on halving after one
// fell behind, which ends.
#include <cstdint>

#include "core/video/stream/stride_steps.h"
#include "testing.h"

namespace {

using foc::video::StrideSteps;
using Why = StrideSteps::Why;

constexpr std::uint32_t kRate = 60;
constexpr std::uint32_t kSlowUs = 150'000;  // the encoder's calls behind a heavy preset
constexpr std::uint32_t kQuickUs = 500;     // and after it
constexpr std::uint32_t kEncoded = 7;       // frames it made a second, behind

StrideSteps::Second behind(std::uint32_t call_us = kSlowUs) {
  return StrideSteps::Second{.falling_behind = true,
                             .calm = false,
                             .frames_per_second = kRate,
                             .encoded = kEncoded,
                             .longest_call_us = call_us};
}

StrideSteps::Second calm(std::uint32_t call_us) {
  return StrideSteps::Second{.falling_behind = false,
                             .calm = true,
                             .frames_per_second = kRate,
                             .encoded = kRate,
                             .longest_call_us = call_us};
}

// Five seconds behind, from every frame: 1 in 2, 4, 8, 9 (60 / 7 made, rounded up), 10.
void fall_behind(StrideSteps& steps, std::uint32_t call_us = kSlowUs) {
  for (int second = 0; second < 5; ++second) {
    (void)steps.second(behind(call_us));
  }
}

// Calm seconds with these calls until the stride is 1; how many it took (0: never, in `most`).
int seconds_to_every_frame(StrideSteps& steps, std::uint32_t call_us, int most) {
  for (int second = 1; second <= most; ++second) {
    (void)steps.second(calm(call_us));
    if (steps.stride() == 1) {
      return second;
    }
  }
  return 0;
}

FOC_TEST(stride_rises_towards_what_the_encoder_took_at_most_doubling) {
  StrideSteps steps;
  FOC_CHECK(steps.stride() == 1);
  FOC_CHECK(steps.second(behind()) == Why::Behind);
  FOC_CHECK(steps.stride() == 2);  // (needs 9: at most twice)
  (void)steps.second(behind());
  FOC_CHECK(steps.stride() == 4);
  (void)steps.second(behind());
  FOC_CHECK(steps.stride() == 8);
  (void)steps.second(behind());
  FOC_CHECK(steps.stride() == 9);  // what 7 a second needs
  (void)steps.second(behind());
  FOC_CHECK(steps.stride() == 10);  // still behind: a step more
}

FOC_TEST(stride_steps_down_after_calms_while_the_encoder_stays_slow) {
  StrideSteps steps;
  fall_behind(steps);
  const std::uint32_t high = steps.stride();
  // Calm, but its calls are as slow as when it fell behind: a step each 3 calm seconds.
  for (int second = 0; second < 2; ++second) {
    FOC_CHECK(steps.second(calm(kSlowUs / 2)) == Why::None);
  }
  FOC_CHECK(steps.second(calm(kSlowUs / 2)) == Why::Calm);
  FOC_CHECK(steps.stride() == high - 1);
  // A stride that falls behind again within 10 s of a step: the next step needs twice the calm.
  (void)steps.second(behind());
  const std::uint32_t again = steps.stride();
  for (int second = 0; second < 5; ++second) {
    (void)steps.second(calm(kSlowUs / 2));
  }
  FOC_CHECK(steps.stride() == again);
  (void)steps.second(calm(kSlowUs / 2));
  FOC_CHECK(steps.stride() == again - 1);
}

FOC_TEST(stride_halves_once_the_encoder_is_quick_again) {
  // Measured 2026-12-07: one step a calm left 1 in 11 .. 1 in 2 for 35-50 s after a heavy
  // preset. Halved: 1 in 10 -> 5 -> 3 -> 2 -> 1, 3 calm seconds each.
  StrideSteps steps;
  fall_behind(steps);
  FOC_CHECK(steps.stride() == 10);
  for (int second = 0; second < 2; ++second) {
    (void)steps.second(calm(kQuickUs));
  }
  FOC_CHECK(steps.second(calm(kQuickUs)) == Why::CauseGone);
  FOC_CHECK(steps.stride() == 5);
  FOC_CHECK(seconds_to_every_frame(steps, kQuickUs, 60) == 9);
  // Stepped one at a time with the encoder still slow: 9 steps of 3 s at the least.
  StrideSteps slow;
  fall_behind(slow);
  FOC_CHECK(seconds_to_every_frame(slow, kSlowUs / 2, 120) == 27);
}

FOC_TEST(the_slow_stretchs_last_call_does_not_hide_a_quick_encoder) {
  // Measured 2026-12-25 (a laptop slowing itself to a tenth for 20-30 s): the stride wobbled
  // through the stretch - calm steps that fell behind again soon - and the first calm second
  // after it still held the stretch's last call. Judged on the calm's slowest call, the
  // encoder never looked quick again: 1 in 10 for the steps' 12 s, then halvings - 24 s to
  // every frame. On its latest seconds: halved after 3 quick ones, every frame in 13 s.
  StrideSteps steps;
  fall_behind(steps);
  for (int round = 0; round < 2; ++round) {
    for (int second = 0; second < 12 && steps.second(calm(kSlowUs / 2)) != Why::Calm; ++second) {
    }
    (void)steps.second(behind());
  }
  FOC_CHECK(steps.stride() == 10);
  constexpr std::uint32_t kStretchsLastUs = 99'000;
  FOC_CHECK(steps.second(calm(kStretchsLastUs)) == Why::None);
  FOC_CHECK(steps.second(calm(kQuickUs)) == Why::None);
  FOC_CHECK(steps.second(calm(kQuickUs)) == Why::None);
  FOC_CHECK(steps.second(calm(kQuickUs)) == Why::CauseGone);
  FOC_CHECK(steps.stride() == 5);
  FOC_CHECK(seconds_to_every_frame(steps, kQuickUs, 60) == 9);
  // A slow call within the calm starts the count again.
  StrideSteps again;
  fall_behind(again);
  (void)again.second(calm(kQuickUs));
  (void)again.second(calm(kQuickUs));
  FOC_CHECK(again.second(calm(kSlowUs / 2)) == Why::Calm);  // (the steps' 3 calm seconds)
  FOC_CHECK(again.stride() == 9);
  (void)again.second(calm(kQuickUs));
  (void)again.second(calm(kQuickUs));
  FOC_CHECK(again.second(calm(kQuickUs)) == Why::CauseGone);
  FOC_CHECK(again.stride() == 5);
}

FOC_TEST(a_halving_that_falls_behind_holds_halvings_for_a_minute_then_lets_them_go) {
  StrideSteps steps;
  fall_behind(steps);
  for (int second = 0; second < 3; ++second) {
    (void)steps.second(calm(kQuickUs));
  }
  FOC_CHECK(steps.stride() == 5);
  // Behind again 2 s later: halvings wait a minute; steps need twice the calm (6 s).
  (void)steps.second(calm(kQuickUs));
  FOC_CHECK(steps.second(behind()) == Why::Behind);
  const std::uint32_t raised = steps.stride();
  for (int second = 0; second < 5; ++second) {
    FOC_CHECK(steps.second(calm(kQuickUs)) == Why::None);
  }
  FOC_CHECK(steps.second(calm(kQuickUs)) == Why::Calm);
  FOC_CHECK(steps.stride() == raised - 1);
  // Behind once more, for a minute: still within the hold, quick calls only step.
  for (int second = 0; second < 40; ++second) {
    (void)steps.second(behind());
  }
  FOC_CHECK(steps.stride() == StrideSteps::kMostStride);
  for (int second = 0; second < 3; ++second) {
    FOC_CHECK(steps.second(calm(kQuickUs)) == Why::None);  // (the steps' calm is 12 s now)
  }
  // The minute over: halving again.
  for (int second = 0; second < 20; ++second) {
    (void)steps.second(behind());
  }
  for (int second = 0; second < 2; ++second) {
    (void)steps.second(calm(kQuickUs));
  }
  FOC_CHECK(steps.second(calm(kQuickUs)) == Why::CauseGone);
  FOC_CHECK(steps.stride() == StrideSteps::kMostStride / 2);
}

FOC_TEST(a_calm_minute_at_every_frame_forgives_the_calm_needed) {
  StrideSteps steps;
  fall_behind(steps, kQuickUs);  // behind with quick calls: not the encoder - steps only
  (void)seconds_to_every_frame(steps, kQuickUs, 200);
  FOC_CHECK(steps.stride() == 1);
  // A step that fell behind soon: the calm needed doubled.
  fall_behind(steps, kQuickUs);
  for (int second = 0; second < 3; ++second) {
    (void)steps.second(calm(kQuickUs));
  }
  (void)steps.second(behind(kQuickUs));
  (void)seconds_to_every_frame(steps, kQuickUs, 600);
  FOC_CHECK(steps.stride() == 1);
  for (int second = 0; second < 60; ++second) {
    (void)steps.second(calm(kQuickUs));
  }
  // Forgiven: from 1 in 2, a step after 3 calm seconds again.
  (void)steps.second(behind(kQuickUs));
  FOC_CHECK(steps.stride() == 2);
  for (int second = 0; second < 2; ++second) {
    (void)steps.second(calm(kQuickUs));
  }
  FOC_CHECK(steps.second(calm(kQuickUs)) == Why::Calm);
  FOC_CHECK(steps.stride() == 1);
}

}  // namespace
