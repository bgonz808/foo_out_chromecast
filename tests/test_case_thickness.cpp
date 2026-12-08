// A jewel case as thick as its release's discs (core/video/layout/case_thickness.h): the steps by
// discs (1-2 +0, 3-4 +8, 5-6 +16, 7 and more +24 mm), the tags as files carry them ("02", "1/2",
// only a disc number), and nothing more where nothing is known.
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>

#include "core/video/layout/case_thickness.h"
#include "testing.h"

namespace {

using foc::video::layout::case_thickness;
using foc::video::layout::disc_steps;
using foc::video::layout::discs_told;
using foc::video::layout::kMostDiscSteps;

constexpr std::uint32_t kReal = 104;  // the setting's default, 10.4 mm

// A track's two tags.
struct Tags {
  std::wstring_view number;
  std::wstring_view total;
};

constexpr Tags track(std::wstring_view number, std::wstring_view total = {}) {
  return Tags{.number = number, .total = total};
}

// A release's discs: the most its tracks tell (as the band's worker takes them).
std::uint32_t release_discs(std::span<const Tags> tracks) {
  std::uint32_t discs = 0;
  for (const Tags& track : tracks) {
    discs = std::max(discs, discs_told(track.number, track.total));
  }
  return discs;
}

FOC_TEST(case_thickness_by_discs) {
  // discs -> millimetres more, tenths.
  constexpr std::array<std::uint32_t, 13> kMore{0, 0, 0, 80, 80, 160, 160, 240, 240, 240, 240, 240, 240};
  for (std::uint32_t discs = 0; discs < kMore.size(); ++discs) {
    FOC_CHECK(case_thickness(kReal, disc_steps(discs)) == kReal + kMore.at(discs));
  }
  // The setting is where it starts, whatever it is.
  FOC_CHECK(case_thickness(44, disc_steps(1)) == 44 && case_thickness(304, disc_steps(4)) == 384);
}

FOC_TEST(case_thickness_capped) {
  FOC_CHECK(disc_steps(7) == kMostDiscSteps && disc_steps(9) == kMostDiscSteps);
  FOC_CHECK(disc_steps(100) == kMostDiscSteps &&
            disc_steps(std::numeric_limits<std::uint32_t>::max()) == kMostDiscSteps);
  FOC_CHECK(case_thickness(kReal, 7) == kReal + 240);  // steps past the most: the most
  FOC_CHECK(discs_told(L"4294967296", L"") == foc::video::layout::disc_tags::kMostTold);  // no overflow
}

FOC_TEST(case_thickness_unknown_counts_add_nothing) {
  FOC_CHECK(discs_told(L"", L"") == 0 && disc_steps(0) == 0);
  for (const std::wstring_view junk : {L"two", L"2a", L"Disc 3", L"1, 2", L"-3", L"/", L" ", L"0", L"3.5"}) {
    FOC_CHECK(discs_told(junk, L"") == 0);
    FOC_CHECK(discs_told(L"", junk) == 0);
  }
  FOC_CHECK(case_thickness(kReal, disc_steps(discs_told(L"Disc 3", L"lots"))) == kReal);
}

FOC_TEST(case_thickness_tag_forms) {
  FOC_CHECK(discs_told(L"02", L"") == 2 && discs_told(L"", L"04") == 4);  // zero-padded
  FOC_CHECK(discs_told(L" 3 ", L"") == 3);
  FOC_CHECK(discs_told(L"1/2", L"") == 2);  // disc 1 of 2: the part after the slash, the total
  FOC_CHECK(discs_told(L"3/6", L"") == 6 && discs_told(L"01/06", L"") == 6);
  FOC_CHECK(discs_told(L"2/", L"") == 2 && discs_told(L"/5", L"") == 5);
  FOC_CHECK(discs_told(L"1 / 9", L"") == 9);
  FOC_CHECK(discs_told(L"1", L"6") == 6 && discs_told(L"5", L"4") == 5);  // the larger of the two
  FOC_CHECK(discs_told(L"1/2", L"8") == 8);
}

FOC_TEST(case_thickness_release_by_its_tracks) {
  // Only disc numbers: a track on disc 4 makes four discs (+8), wherever it is in the run.
  constexpr std::array<Tags, 4> kNumbersOnly{track(L"1"), track(L"4"), track(L"2"), track(L"")};
  FOC_CHECK(release_discs(kNumbersOnly) == 4 && disc_steps(release_discs(kNumbersOnly)) == 1);
  // "x/y" on every track; and a total on one track only.
  constexpr std::array<Tags, 2> kSlashed{track(L"1/6"), track(L"2/6")};
  FOC_CHECK(release_discs(kSlashed) == 6 && disc_steps(release_discs(kSlashed)) == 2);
  constexpr std::array<Tags, 3> kOneTotal{track(L"01"), track(L"", L"09"), track(L"02")};
  FOC_CHECK(disc_steps(release_discs(kOneTotal)) == kMostDiscSteps);
  // A single disc, told or not; a double album.
  constexpr std::array<Tags, 2> kSingle{track(L"1", L"1"), track(L"1", L"1")};
  constexpr std::array<Tags, 2> kDouble{track(L"1/2"), track(L"2/2")};
  constexpr std::array<Tags, 1> kUntagged{track(L"")};
  FOC_CHECK(disc_steps(release_discs(kSingle)) == 0 && disc_steps(release_discs(kDouble)) == 0 &&
            disc_steps(release_discs(kUntagged)) == 0);
}

}  // namespace
