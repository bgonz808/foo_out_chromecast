// How large a hosted visualizer draws (core/video/host/draw_scale.h): smaller at once when
// it falls behind, larger a step at a time after a calm, back at once from a step too
// large, and whole again - for good - when smaller did not make it faster.
#include <cstdint>
#include <optional>

#include "core/video/host/draw_scale.h"
#include "testing.h"

namespace {

using foc::video::drawn_side;
using foc::video::DrawScale;

constexpr std::uint32_t kWanted = 60;

// Seconds of `drawn` pictures (of 60 wanted); the last change they made, if any.
std::optional<DrawScale::Change> seconds(DrawScale& scale, std::uint32_t count, std::uint32_t drawn) {
  std::optional<DrawScale::Change> last;
  for (std::uint32_t second = 0; second < count; ++second) {
    if (const std::optional<DrawScale::Change> change = scale.second(drawn, kWanted, true); change) {
      last = change;
    }
  }
  return last;
}

FOC_TEST(a_visualizer_that_keeps_up_draws_its_whole_place) {
  DrawScale scale;
  FOC_CHECK(!seconds(scale, 600, 60));
  FOC_CHECK(!seconds(scale, 600, 52));  // (85 % and more: keeping up)
  FOC_CHECK(scale.eighths() == DrawScale::kWhole);
}

FOC_TEST(a_second_or_two_behind_is_not_enough) {
  DrawScale scale;
  for (int round = 0; round < 50; ++round) {
    FOC_CHECK(!seconds(scale, 2, 20));
    FOC_CHECK(!seconds(scale, 1, 60));
  }
  FOC_CHECK(scale.eighths() == DrawScale::kWhole);
}

FOC_TEST(seconds_that_say_nothing_are_not_judged) {
  DrawScale scale;
  for (int second = 0; second < 100; ++second) {
    FOC_CHECK(!scale.second(5, kWanted, false));  // idle, catching up, starting
    FOC_CHECK(!scale.second(0, 0, true));         // nothing wanted
  }
  FOC_CHECK(scale.eighths() == DrawScale::kWhole);
}

FOC_TEST(far_behind_goes_straight_to_the_size_it_needs_and_never_below_half) {
  // projectM at 2160p on Intel graphics: 7 of 60.
  DrawScale scale;
  const std::optional<DrawScale::Change> change = seconds(scale, 3, 7);
  FOC_CHECK(change && change->why == DrawScale::Why::Behind && change->eighths == DrawScale::kLeast);
  // A little behind: a step.
  DrawScale near;
  const std::optional<DrawScale::Change> step = seconds(near, 3, 48);
  FOC_CHECK(step && step->eighths == DrawScale::kWhole - 1);
}

FOC_TEST(it_grows_back_a_step_after_a_calm_and_backs_down_at_once_with_a_longer_calm) {
  DrawScale scale;
  const std::optional<DrawScale::Change> half = seconds(scale, 3, 7);
  FOC_CHECK(half && half->eighths == 4);
  // Half size: it keeps up (after the settling seconds and the check).
  FOC_CHECK(!seconds(scale, 2 + 3, 60));
  std::optional<DrawScale::Change> grew = seconds(scale, 30, 60);
  FOC_CHECK(grew && grew->why == DrawScale::Why::Calm && grew->eighths == 5);
  grew = seconds(scale, 2 + 30, 60);
  FOC_CHECK(grew && grew->eighths == 6);
  // At 6 it falls behind: back to 5 after a few seconds, and the next try waits twice as long.
  const std::optional<DrawScale::Change> back = seconds(scale, 2 + 3, 40);
  FOC_CHECK(back && back->why == DrawScale::Why::BackDown && back->eighths == 5);
  FOC_CHECK(!seconds(scale, 2 + 59, 60));
  grew = seconds(scale, 1, 60);
  FOC_CHECK(grew && grew->eighths == 6);
}

FOC_TEST(a_shrink_that_did_not_help_is_undone_and_not_tried_again) {
  // A visualizer that draws 30 a second whatever its size.
  DrawScale scale;
  const std::optional<DrawScale::Change> shrunk = seconds(scale, 3, 30);
  FOC_CHECK(shrunk && shrunk->why == DrawScale::Why::Behind);
  const std::optional<DrawScale::Change> undone = seconds(scale, 2 + 3, 30);
  FOC_CHECK(undone && undone->why == DrawScale::Why::NoHelp && undone->eighths == DrawScale::kWhole);
  FOC_CHECK(scale.given_up());
  FOC_CHECK(!seconds(scale, 400, 30));
  FOC_CHECK(scale.eighths() == DrawScale::kWhole);
  // Not for good (the user: "don't lock us out in perpetuity!"): after a while, another try
  // (the first change to come; undone again later, for the same reason).
  std::optional<DrawScale::Change> again;
  for (int second = 0; second < 100 && !again; ++second) {
    again = scale.second(30, kWanted, true);
  }
  FOC_CHECK(again && again->why == DrawScale::Why::Behind);
}

FOC_TEST(a_shrink_that_drew_faster_but_left_the_stream_as_slow_is_undone) {
  // Behind at 30 of 60 (drawing and shown alike): smaller.
  DrawScale scale;
  std::optional<DrawScale::Change> change;
  for (int second = 0; second < 3; ++second) {
    change = scale.second(30, 30, kWanted, true);
  }
  FOC_CHECK(change && change->why == DrawScale::Why::Behind);
  // Then it draws all 60 - but the stream still shows 30 (the encoder holds it): undone.
  std::optional<DrawScale::Change> undone;
  for (int second = 0; second < 2 + 3 && !undone; ++second) {
    undone = scale.second(60, 30, kWanted, true);
  }
  FOC_CHECK(undone && undone->why == DrawScale::Why::Held && undone->eighths == DrawScale::kWhole);
  FOC_CHECK(scale.given_up());
}

FOC_TEST(a_shrink_the_stream_followed_stays) {
  DrawScale scale;
  for (int second = 0; second < 3; ++second) {
    (void)scale.second(30, 30, kWanted, true);
  }
  for (int second = 0; second < 2 + 3; ++second) {
    const std::optional<DrawScale::Change> next = scale.second(60, 58, kWanted, true);
    FOC_CHECK(!next);
  }
  FOC_CHECK(!scale.given_up() && scale.eighths() < DrawScale::kWhole);
}

FOC_TEST(a_size_the_visualizer_gave_no_picture_at_is_left_and_not_tried_for_a_while) {
  DrawScale scale;
  const std::optional<DrawScale::Change> shrunk = seconds(scale, 3, 7);
  FOC_CHECK(shrunk && shrunk->eighths == DrawScale::kLeast);
  scale.refused(DrawScale::kWhole);
  FOC_CHECK(scale.eighths() == DrawScale::kWhole && scale.given_up());
  FOC_CHECK(!seconds(scale, 300, 7));
}

FOC_TEST(a_shrink_that_helped_but_not_enough_goes_on_down) {
  DrawScale scale;
  const std::optional<DrawScale::Change> first = seconds(scale, 3, 40);
  FOC_CHECK(first && first->eighths == 6);  // sqrt(40/60) of 8: 6.5
  // Faster (40 -> 50) but still behind: on down, not undone.
  const std::optional<DrawScale::Change> next = seconds(scale, 2 + 3 + 3, 50);
  FOC_CHECK(next && next->why == DrawScale::Why::Behind && next->eighths == 5);
  FOC_CHECK(!scale.given_up());
}

FOC_TEST(a_pixel_budget_keeps_the_shape_and_never_goes_below_half_a_side) {
  using foc::video::drawn_within;
  using foc::video::DrawnSize;
  // 2160p's place (3600 x 1280, 4.6 Mpx) within 1080p's pixels (2.07 Mpx): about two
  // thirds of a side, the shape kept.
  const DrawnSize at_1080p = drawn_within(3600, 1280, foc::video::k1080pKilopixels);
  FOC_CHECK(at_1080p.width == 2414 && at_1080p.height == 858);
  FOC_CHECK(static_cast<double>(at_1080p.width) * at_1080p.height <= 2'074'000.0);
  // Within 720p's (0.92 Mpx): a third of a side would do it - half is the least.
  FOC_CHECK(
      (drawn_within(3600, 1280, foc::video::k720pKilopixels) == DrawnSize{.width = 1800, .height = 640}));
  // 1440p's place (2400 x 853, 2.05 Mpx) fits 1080p's budget: drawn whole (sides even).
  FOC_CHECK(
      (drawn_within(2400, 853, foc::video::k1080pKilopixels) == DrawnSize{.width = 2400, .height = 852}));
  // No budget: whole.
  FOC_CHECK((drawn_within(3600, 1280, 0) == DrawnSize{.width = 3600, .height = 1280}));
}

FOC_TEST(resolution_kept_gives_way_only_far_behind_for_long) {
  using foc::video::DrawScale;
  DrawScale eager(foc::video::draw_scale_settings(true));
  DrawScale reluctant(foc::video::draw_scale_settings(false));
  // Three seconds at 60 %: the eager one shrinks, the reluctant one does not.
  std::optional<DrawScale::Change> eager_change;
  std::optional<DrawScale::Change> reluctant_change;
  for (int second = 0; second < 3; ++second) {
    eager_change = eager.second(36, 60, true);
    reluctant_change = reluctant.second(36, 60, true);
  }
  FOC_CHECK(eager_change.has_value());
  FOC_CHECK(!reluctant_change.has_value());
  // Ten seconds at 40 %: now it does.
  for (int second = 0; second < 10 && !reluctant_change; ++second) {
    reluctant_change = reluctant.second(24, 60, true);
  }
  FOC_CHECK(reluctant_change.has_value());
}

FOC_TEST(the_size_is_judged_on_the_visualizers_own_drawing_not_a_slow_encoders) {
  using foc::video::drawable;
  using foc::video::StageSecond;
  // 50 ms a picture, the encoder 10: it could draw 20 of the 60 wanted.
  FOC_CHECK(drawable(StageSecond{.draws = 20, .draw_us = 1'000'000, .encodes = 20, .encode_us = 200'000},
                     kWanted) == 20U);
  // 30 ms a picture but the encoder 60: the encoder holds the stream - the size is not judged.
  FOC_CHECK(
      !drawable(StageSecond{.draws = 16, .draw_us = 480'000, .encodes = 16, .encode_us = 960'000}, kWanted));
  // The encoder slow but the visualizer quick enough for all: a calm second for the size.
  FOC_CHECK(drawable(StageSecond{.draws = 15, .draw_us = 75'000, .encodes = 15, .encode_us = 900'000},
                     kWanted) == kWanted);
  // Nothing drawn (no picture came): says nothing.
  FOC_CHECK(!drawable(StageSecond{.encodes = 10, .encode_us = 100'000}, kWanted));
  // No encoder seen (a route without a card hand-over): judged on the drawing alone.
  FOC_CHECK(drawable(StageSecond{.draws = 30, .draw_us = 1'000'000}, kWanted) == 30U);
}

FOC_TEST(a_drawn_side_is_even_and_never_nothing) {
  FOC_CHECK(drawn_side(3600, 8) == 3600);
  FOC_CHECK(drawn_side(1280, 4) == 640);
  FOC_CHECK(drawn_side(853, 8) == 852);
  FOC_CHECK(drawn_side(853, 5) == 532);
  FOC_CHECK(drawn_side(1, 4) == 2);
}

}  // namespace
