// Layout C's side cases along their rows (core/video/layout/case_spacing.h): neighbors part only where
// they would cut into each other, the setting's own look kept; at Shelf, each case touching the next
// whatever its thickness, turned or facing out.
#include <array>
#include <cmath>
#include <cstddef>

#include "core/video/layout/case_spacing.h"
#include "testing.h"

namespace {

using foc::video::layout::case_pitch;
using foc::video::layout::kCaseClearance;
using foc::video::layout::row_offsets;
using foc::video::layout::RowCase;
using foc::video::layout::RowGrid;
using foc::video::layout::shelf_share;

constexpr float kWidth = 142.0F;
constexpr float kUsual = 10.4F;
constexpr float kThree = 18.4F;  // 3-4 discs
constexpr float kSeven = 34.4F;  // 7 and more
constexpr float kMostTurn = 1.53F;
constexpr float kNear = 0.01F;

bool near(float one, float other) {
  return std::fabs(one - other) < kNear;
}

// The row as laid out: each pair at least as far apart as it needs.
template <std::size_t N>
bool apart(const std::array<RowCase, N>& row, const RowGrid& grid, const std::array<float, N>& offsets) {
  for (std::size_t at = 1; at < N; ++at) {
    const float pitch = grid.pitch + offsets.at(at) - offsets.at(at - 1);
    if (pitch < case_pitch(row.at(at - 1), row.at(at), grid.width) - kCaseClearance - kNear) {
      return false;
    }
  }
  return true;
}

FOC_TEST(case_spacing_keeps_the_face_on_grid) {
  // Facing (or tilted a little), side by side: a thicker case needs no more room along the row.
  for (const float tilt : {0.0F, 0.052F}) {
    const RowGrid grid{.width = kWidth, .pitch = kWidth, .usual = {.thickness = kUsual, .turn = tilt}};
    const std::array<RowCase, 3> row{RowCase{.thickness = kSeven, .turn = tilt},
                                     RowCase{.thickness = kThree, .turn = tilt},
                                     RowCase{.thickness = kUsual, .turn = tilt}};
    std::array<float, 3> offsets{};
    row_offsets(row, grid, offsets);
    FOC_CHECK(offsets == (std::array<float, 3>{}));
  }
}

FOC_TEST(case_spacing_parts_thick_cases_only_where_they_would_cut) {
  // 85%: a pitch of 21.3 mm, turned 78 degrees. Single and 3-disc cases fit; 7 discs beside 3 do not.
  const float turn = 1.365F;
  const RowGrid wide{.width = kWidth, .pitch = 21.3F, .usual = {.thickness = kUsual, .turn = turn}};
  const std::array<RowCase, 4> row{
      RowCase{.thickness = kUsual, .turn = turn}, RowCase{.thickness = kThree, .turn = turn},
      RowCase{.thickness = kSeven, .turn = turn}, RowCase{.thickness = kUsual, .turn = turn}};
  std::array<float, 4> offsets{};
  row_offsets(row, wide, offsets);
  FOC_CHECK(offsets.at(0) == 0.0F && offsets.at(1) == 0.0F);
  const float needed = (((kThree + kSeven) / 2.0F) / std::sin(turn)) + kCaseClearance;
  FOC_CHECK(near(offsets.at(2), needed - 21.3F));
  const float after = (((kSeven + kUsual) / 2.0F) / std::sin(turn)) + kCaseClearance;  // (more than 21.3 too)
  FOC_CHECK(near(offsets.at(3) - offsets.at(2), after - 21.3F));
  FOC_CHECK(apart(row, wide, offsets));
  // 90%: 14.2 mm. A 3-disc case cut into its single neighbors: no more.
  const RowGrid tight{.width = kWidth, .pitch = 14.2F, .usual = {.thickness = kUsual, .turn = kMostTurn}};
  const std::array<RowCase, 3> three{RowCase{.thickness = kUsual, .turn = kMostTurn},
                                     RowCase{.thickness = kThree, .turn = kMostTurn},
                                     RowCase{.thickness = kUsual, .turn = kMostTurn}};
  std::array<float, 3> moved{};
  row_offsets(three, tight, moved);
  FOC_CHECK(moved.at(1) > 0.0F && near(moved.at(2), 2.0F * moved.at(1)));
  FOC_CHECK(apart(three, tight, moved));
}

FOC_TEST(case_spacing_shelf_cases_touch_whatever_their_thickness) {
  const RowCase usual{.thickness = kUsual, .turn = kMostTurn};
  const float share = shelf_share(usual, kWidth);
  // Two of the setting's cases touching: a little over their thickness apart (7.5% of a case's width).
  FOC_CHECK(share > 0.074F && share < 0.076F);
  const RowGrid shelf{.width = kWidth, .pitch = share * kWidth, .usual = usual, .shelf = true};
  const std::array<RowCase, 4> row{RowCase{.thickness = kThree, .turn = kMostTurn}, usual,
                                   RowCase{.thickness = kSeven, .turn = kMostTurn}, usual};
  std::array<float, 4> offsets{};
  row_offsets(row, shelf, offsets);
  // The first's inner side where the setting's case has it: out by its extra thickness's half.
  FOC_CHECK(near(offsets.at(0), ((kThree - kUsual) / 2.0F) * std::sin(kMostTurn)));
  for (std::size_t at = 1; at < row.size(); ++at) {
    const float pitch = shelf.pitch + offsets.at(at) - offsets.at(at - 1);
    FOC_CHECK(near(pitch, case_pitch(row.at(at - 1), row.at(at), kWidth)));  // touching
  }
  // All of the setting's: the grid as it is.
  const std::array<RowCase, 3> plain{usual, usual, usual};
  std::array<float, 3> none{};
  row_offsets(plain, shelf, none);
  FOC_CHECK(none == (std::array<float, 3>{}));
}

FOC_TEST(case_spacing_a_case_facing_out_parts_its_neighbors) {
  const RowCase usual{.thickness = kUsual, .turn = kMostTurn};
  const RowCase facing{.thickness = kUsual, .turn = 0.0F};
  const RowGrid shelf{
      .width = kWidth, .pitch = shelf_share(usual, kWidth) * kWidth, .usual = usual, .shelf = true};
  const std::array<RowCase, 3> row{usual, facing, usual};
  std::array<float, 3> offsets{};
  row_offsets(row, shelf, offsets);
  FOC_CHECK(offsets.at(0) == 0.0F);
  // Its whole width along the row, half each side, and its neighbors' reaches.
  const float reach = ((kWidth * std::cos(kMostTurn)) + (kUsual * std::sin(kMostTurn))) / 2.0F;
  FOC_CHECK(near(shelf.pitch + offsets.at(1), (kWidth / 2.0F) + reach + kCaseClearance));
  FOC_CHECK(near(offsets.at(2) - offsets.at(1), offsets.at(1)));
  // Facing out first: its inner side where a turned one's is.
  const std::array<RowCase, 2> first{facing, usual};
  std::array<float, 2> out{};
  row_offsets(first, shelf, out);
  FOC_CHECK(near(out.at(0), (kWidth / 2.0F) - reach));
}

}  // namespace
