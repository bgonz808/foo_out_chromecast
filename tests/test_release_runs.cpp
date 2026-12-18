// One slot per run of the same release (core/video/layout/release_runs.h): an album played in a
// row is one slot; a release is its cover's bytes, else its album artist and album; the nearest
// releases first on both sides.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "core/video/layout/release_runs.h"
#include "testing.h"

namespace {

using foc::video::layout::release_hash;
using foc::video::layout::ReleaseKey;
using foc::video::layout::Releases;
using foc::video::layout::releases_around;
using foc::video::layout::same_release;

constexpr ReleaseKey kAlbumA{.cover = 11, .text = 1};
constexpr ReleaseKey kAlbumB{.cover = 22, .text = 2};
constexpr ReleaseKey kSingle{.cover = 0, .text = 3};
constexpr ReleaseKey kAlbumC{.cover = 33, .text = 4};
constexpr ReleaseKey kUnknown{};

FOC_TEST(release_the_cover_decides_else_the_text) {
  FOC_CHECK(
      same_release(ReleaseKey{.cover = 5, .text = 1}, ReleaseKey{.cover = 5, .text = 2}));  // disc 2's album
  FOC_CHECK(
      !same_release(ReleaseKey{.cover = 5, .text = 1}, ReleaseKey{.cover = 6, .text = 1}));  // same name
  FOC_CHECK(
      same_release(ReleaseKey{.cover = 5, .text = 1}, ReleaseKey{.cover = 0, .text = 1}));  // one has none
  FOC_CHECK(!same_release(kUnknown, kUnknown));  // nothing known: never one release
  FOC_CHECK(!same_release(ReleaseKey{.cover = 0, .text = 1}, ReleaseKey{.cover = 0, .text = 2}));
}

FOC_TEST(release_runs_one_slot_each_nearest_first) {
  // A A A | B B | single | C C (current: B's second track)
  constexpr std::array<ReleaseKey, 8> kTimeline{kAlbumA, kAlbumA, kAlbumA, kAlbumB,
                                                kAlbumB, kSingle, kAlbumC, kAlbumC};
  const Releases around = releases_around(kTimeline, 4, 4);
  FOC_CHECK(around.before_count == 1U && around.before.at(0) == 0U);  // A, from its first track
  FOC_CHECK(around.after_count == 2U && around.after.at(0) == 5U && around.after.at(1) == 6U);
  const Releases few = releases_around(kTimeline, 0, 1);
  FOC_CHECK(few.before_count == 0U && few.after_count == 1U && few.after.at(0) == 3U);
}

FOC_TEST(release_played_again_later_is_a_run_of_its_own) {
  constexpr std::array<ReleaseKey, 5> kTimeline{kAlbumA, kAlbumB, kAlbumA, kAlbumA, kAlbumC};
  const Releases around = releases_around(kTimeline, 4, 4);
  FOC_CHECK(around.before_count == 3U);
  FOC_CHECK(around.before.at(0) == 2U && around.before.at(1) == 1U && around.before.at(2) == 0U);
}

FOC_TEST(release_tracks_known_by_nothing_are_each_a_slot) {
  constexpr std::array<ReleaseKey, 4> kTimeline{kUnknown, kUnknown, kAlbumA, kUnknown};
  const Releases around = releases_around(kTimeline, 2, 4);
  FOC_CHECK(around.before_count == 2U && around.before.at(0) == 1U && around.before.at(1) == 0U);
  FOC_CHECK(around.after_count == 1U && around.after.at(0) == 3U);
}

FOC_TEST(release_as_many_as_wanted_and_never_past_the_grid) {
  // (More tracks either side than a side's slots: every slot could be filled.)
  constexpr std::size_t kMiddle = foc::video::layout::kMostSlots + 8;
  std::array<ReleaseKey, (2 * kMiddle) + 1> timeline{};
  for (std::size_t track = 0; track < timeline.size(); ++track) {
    timeline.at(track) = ReleaseKey{.cover = track + 1, .text = 0};
  }
  const Releases two = releases_around(timeline, kMiddle, 2);
  FOC_CHECK(two.before_count == 2U && two.after_count == 2U);
  const Releases most = releases_around(timeline, kMiddle, 1000);
  FOC_CHECK(most.before_count == foc::video::layout::kMostSlots &&
            most.after_count == foc::video::layout::kMostSlots);
  const Releases past = releases_around(timeline, timeline.size(), 4);
  FOC_CHECK(past.before_count == 0U && past.after_count == 0U);
}

FOC_TEST(release_hash_is_never_the_unknown_zero) {
  FOC_CHECK(release_hash(std::wstring_view{}) == 0U);
  FOC_CHECK(release_hash(std::wstring_view(L"The Test Signals|Layouts")) != 0U);
  FOC_CHECK(release_hash(std::wstring_view(L"a")) != release_hash(std::wstring_view(L"b")));
  constexpr std::array<std::byte, 3> kBytes{std::byte{1}, std::byte{2}, std::byte{3}};
  constexpr std::array<std::byte, 3> kOther{std::byte{1}, std::byte{2}, std::byte{4}};
  FOC_CHECK(release_hash(kBytes) != 0U && release_hash(kBytes) != release_hash(kOther));
}

}  // namespace
