// What a picture shows between two tracks of a skip (core/timing/track_gap.h): the track a Next goes
// to if known, else the one before, for a while - never "Nothing is playing" while one is on its way.
#include <array>
#include <chrono>
#include <cstddef>
#include <optional>
#include <span>

#include "core/timing/track_gap.h"
#include "testing.h"

namespace {

using foc::track_gap::kHoldAtMost;
using foc::track_gap::Moment;
using foc::track_gap::next_after;
using foc::track_gap::Shown;
using foc::track_gap::shown;
using std::chrono::milliseconds;

constexpr milliseconds kOpening{245};  // the longest seen in the sandbox, from a network share

FOC_TEST(track_gap_a_named_track_is_shown) {
  FOC_CHECK(shown(Moment{.playing = true, .named = true}) == Shown::Named);
  FOC_CHECK(shown(Moment{.playing = true, .named = true, .skipping_for = kOpening, .next_known = true}) ==
            Shown::Named);
}

FOC_TEST(track_gap_a_skip_shows_the_next_track_if_known_else_the_one_before) {
  FOC_CHECK(
      shown(Moment{.playing = true, .skipping_for = kOpening, .next_known = true, .before_known = true}) ==
      Shown::Next);
  FOC_CHECK(shown(Moment{.playing = true, .skipping_for = kOpening, .before_known = true}) == Shown::Before);
  FOC_CHECK(shown(Moment{.playing = true, .skipping_for = kOpening}) == Shown::Nothing);
}

FOC_TEST(track_gap_nothing_once_stopped_or_without_a_skip) {
  // Stopped (Stop, the end of the playlist): at once, whatever was known.
  FOC_CHECK(shown(Moment{.skipping_for = kOpening, .next_known = true, .before_known = true}) ==
            Shown::Nothing);
  // Playing with no track named, but no skip seen (the preview opened in the middle of one).
  FOC_CHECK(shown(Moment{.playing = true, .before_known = true}) == Shown::Nothing);
}

FOC_TEST(track_gap_the_hold_ends) {
  const Moment late{.playing = true, .skipping_for = kHoldAtMost, .next_known = true, .before_known = true};
  FOC_CHECK(shown(late) == Shown::Nothing);
  const Moment just{.playing = true,
                    .skipping_for = kHoldAtMost - milliseconds{1},
                    .next_known = true,
                    .before_known = true};
  FOC_CHECK(shown(just) == Shown::Next);
}

FOC_TEST(track_gap_next_steps_along_the_tracks_around) {
  // Two played, the playing one (7), three to come.
  constexpr std::array<int, 6> kOrder{1, 2, 7, 8, 9, 10};
  const std::span<const int> order(kOrder);
  constexpr std::size_t kPlaying = 2;
  FOC_CHECK(next_after(order, kPlaying, 7) == std::optional<std::size_t>{3});
  // A second Next before the first's track is named goes on from where that one went.
  FOC_CHECK(next_after(order, kPlaying, 8) == std::optional<std::size_t>{4});
  // Past the end, before the track playing, or not among them: not known.
  FOC_CHECK(!next_after(order, kPlaying, 10).has_value());
  FOC_CHECK(!next_after(order, kPlaying, 1).has_value());
  FOC_CHECK(!next_after(order, kPlaying, 42).has_value());
  // None playing (its place past the end), or nothing around it.
  FOC_CHECK(!next_after(order, kOrder.size(), 7).has_value());
  FOC_CHECK(!next_after(std::span<const int>{}, 0, 7).has_value());
}

FOC_TEST(track_gap_a_track_twice_in_a_row_goes_to_the_next_place) {
  // The same track twice in the playlist: a Next from the first goes to the second place.
  constexpr std::array<int, 4> kOrder{5, 5, 6, 7};
  FOC_CHECK(next_after(std::span<const int>(kOrder), 0, 5) == std::optional<std::size_t>{1});
}

}  // namespace
