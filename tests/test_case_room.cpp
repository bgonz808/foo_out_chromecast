// How far layout C's jewel cases may move without meeting a neighbor (core/video/layout/case_room.h):
// all of their motion where the grid leaves room; none where two meet at rest; and over a minute of
// their motions, in rows of thin and thick cases at every overlap, no two ever meet.
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/case_motion.h"
#include "core/video/layout/case_room.h"
#include "core/video/layout/case_view.h"
#include "core/video/layout/cover_stack.h"
#include "core/video/layout/jewel_case.h"
#include "testing.h"

namespace {

using foc::video::layout::band_geometry;
using foc::video::layout::BandGeometry;
using foc::video::layout::BandShape;
using foc::video::layout::case_frame;
using foc::video::layout::case_pose;
using foc::video::layout::case_size;
using foc::video::layout::CaseFrame;
using foc::video::layout::CasePose;
using foc::video::layout::cases_apart;
using foc::video::layout::CaseShape;
using foc::video::layout::kMostSlots;
using foc::video::layout::kRadiansPerDegree;
using foc::video::layout::kRoomClearance;
using foc::video::layout::Liveliness;
using foc::video::layout::motion_reach;
using foc::video::layout::motion_room;
using foc::video::layout::rest_pose;
using foc::video::layout::RoomCase;
using foc::video::layout::stack_turn;

constexpr std::uint32_t kColumns = 10;
constexpr std::size_t kCases = (2 * kColumns) + 1;
constexpr float kTilt = 10.0F * kRadiansPerDegree;
constexpr float kPercent = 100.0F;

// A band's cases as CaseStyle places them (its canvas pixels): a row of ten columns each side - those
// of them reaching into the picture - the current between; each `thick`-th of a side's cases (0: none)
// a box set's (24 mm more), the rest usual.
struct Band {
  std::array<RoomCase, kCases> cases{};
  std::array<std::uint32_t, kCases> phases{};
  std::array<float, kCases> shares{};
  std::size_t count = 0;  // of them laid out
};
Band band_of(std::uint32_t overlap, std::uint32_t thick, Liveliness liveliness) {
  BandShape shape;
  shape.columns = kColumns;
  shape.rows = 1;
  shape.overlap = overlap;
  const BandGeometry geometry = band_geometry(shape);
  const float turn = stack_turn(kTilt, static_cast<float>(overlap) / kPercent);
  CaseShape usual;
  CaseShape box_set;
  box_set.thickness += 24.0F;
  Band band;
  const auto place = [&](std::size_t at, const foc::video::layout::Box& slot, const CasePose& rest,
                         bool boxed, std::uint32_t phase) {
    const CaseShape& made = boxed ? box_set : usual;
    const CaseFrame frame = case_frame(made, slot);
    band.cases.at(at) = RoomCase{.centre_x = frame.centre_x,
                                 .centre_y = frame.centre_y,
                                 .scale = frame.scale,
                                 .size = case_size(made),
                                 .rest = rest,
                                 .reach = motion_reach(liveliness)};
    band.phases.at(at) = phase;
  };
  const std::uint32_t laid = geometry.slots;  // (one row: a slot a column)
  for (std::uint32_t at = 0; at < laid; ++at) {
    const bool boxed = thick != 0 && at % thick == 0;
    place(at, geometry.history.at(at), rest_pose(turn, false), boxed, at);
    place(laid + at, geometry.next.at(at), rest_pose(turn, true), boxed, kMostSlots + at);
  }
  place(std::size_t{2} * laid, geometry.cover, rest_pose(kTilt, false), false, 2 * kMostSlots);
  band.count = (std::size_t{2} * laid) + 1;
  motion_room(std::span<const RoomCase>(band.cases).first(band.count),
              std::span<float>(band.shares).first(band.count));
  return band;
}

// How many times, over a minute at 15 poses a second, two cases that are apart at rest meet.
int meetings(const Band& band, Liveliness liveliness) {
  int met = 0;
  for (std::size_t one = 0; one < band.count; ++one) {
    for (std::size_t other = one + 1; other < band.count; ++other) {
      const RoomCase& mine = band.cases.at(one);
      const RoomCase& theirs = band.cases.at(other);
      if (!cases_apart(mine, mine.rest, theirs, theirs.rest, kRoomClearance)) {
        continue;  // (meeting at rest: no room, no motion - room_none_where_cases_meet_at_rest)
      }
      for (int tick = 0; tick < 60 * 15; ++tick) {
        const double seconds = tick / 15.0;
        const CasePose my_pose =
            case_pose(mine.rest, liveliness, band.shares.at(one), band.phases.at(one), seconds);
        const CasePose their_pose =
            case_pose(theirs.rest, liveliness, band.shares.at(other), band.phases.at(other), seconds);
        met += cases_apart(mine, my_pose, theirs, their_pose, 0.0F) ? 0 : 1;
      }
    }
  }
  return met;
}

FOC_TEST(room_whole_where_the_grid_leaves_room) {
  for (const std::uint32_t thick : {0U, 1U}) {
    for (const Liveliness liveliness : {Liveliness::Subtle, Liveliness::Lively}) {
      const Band band = band_of(0, thick, liveliness);
      FOC_CHECK(band.count >= 3U);
      for (const float share : std::span<const float>(band.shares).first(band.count)) {
        FOC_CHECK(share == 1.0F);
      }
    }
  }
}

FOC_TEST(room_none_where_cases_meet_at_rest) {
  // Two in one place.
  RoomCase one;
  one.centre_x = 100.0F;
  one.centre_y = 100.0F;
  one.size = case_size(CaseShape{});
  one.reach = motion_reach(Liveliness::Lively);
  std::array<RoomCase, 2> pair{one, one};
  std::array<float, 2> shares{};
  motion_room(pair, shares);
  FOC_CHECK(shares[0] == 0.0F && shares[1] == 0.0F);
  // Box sets in the closest stack: their spines' pitch is less than their thickness.
  const Band shelf = band_of(90, 1, Liveliness::Lively);
  FOC_CHECK(!cases_apart(shelf.cases[0], shelf.cases[0].rest, shelf.cases[1], shelf.cases[1].rest, 0.0F));
  FOC_CHECK(shelf.shares[0] == 0.0F && shelf.shares[1] == 0.0F);
  // Far apart, alone: all of it.
  pair[1].centre_x += 1000.0F;
  motion_room(pair, shares);
  FOC_CHECK(shares[0] == 1.0F && shares[1] == 1.0F);
}

FOC_TEST(room_keeps_every_pose_apart) {
  for (const Liveliness liveliness : {Liveliness::Subtle, Liveliness::Lively}) {
    for (const std::uint32_t thick : {0U, 3U}) {
      for (const std::uint32_t overlap : {0U, 10U, 20U, 30U, 50U, 80U, 90U}) {
        const Band band = band_of(overlap, thick, liveliness);
        FOC_CHECK(meetings(band, liveliness) == 0);
      }
    }
  }
  // Without it they would meet: Lively, overlapped 80, every case moving all the way.
  Band unbounded = band_of(80, 0, Liveliness::Lively);
  unbounded.shares.fill(1.0F);
  FOC_CHECK(meetings(unbounded, Liveliness::Lively) > 0);
}

FOC_TEST(room_less_for_a_thicker_neighbor) {
  // The usual cases, then every third a box set's: no case has more room.
  for (const std::uint32_t overlap : {10U, 50U, 80U}) {
    const Band usual = band_of(overlap, 0, Liveliness::Lively);
    const Band mixed = band_of(overlap, 3, Liveliness::Lively);
    FOC_CHECK(mixed.count == usual.count);
    for (std::size_t at = 0; at < usual.count; ++at) {
      FOC_CHECK(mixed.shares.at(at) <= usual.shares.at(at));
    }
  }
}

}  // namespace
