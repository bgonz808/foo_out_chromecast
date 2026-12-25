// Layout C's side cases along their rows, each as far from the next as the two need. The grid
// (band_grid.h) is laid out for cases of the Thickness setting; a release of more discs is thicker
// (case_thickness.h), and where two neighbors would cut into each other they part, the cases beyond
// them moving out with them. At the most overlap - Shelf - the grid's pitch is two of the setting's
// cases touching (shelf_share): each case touches the next whatever its thickness, and the first keeps
// its inner side where the setting's case has it. A side's cases are turned alike (Askew's lean, a few
// degrees in the picture's plane, is not counted). Pure, unit tested.
#pragma once

#include <span>

namespace foc::video::layout {

// A case along a row: how thick (millimetres), how far turned (radians, about the upright axis).
struct RowCase {
  float thickness = 0.0F;
  float turn = 0.0F;
};

// Kept between two neighbors at the least (millimetres): touching, not one in the other.
inline constexpr float kCaseClearance = 0.3F;

// How far apart two neighbors' middles must lie along the row (millimetres), each `width` wide: turned
// alike, as near as their slabs, or their faces side by side, allow; turned unlike, as their reaches
// along the row allow.
[[nodiscard]] float case_pitch(const RowCase& one, const RowCase& other, float width) noexcept;

// The grid's pitch at Shelf, of a case's width: two `usual` cases touching.
[[nodiscard]] float shelf_share(const RowCase& usual, float width) noexcept;

// A row's grid: its cases' width and the pitch it lays them out at (millimetres), the setting's case
// (what the grid was laid out for), and whether it is a shelf.
struct RowGrid {
  float width = 0.0F;
  float pitch = 0.0F;
  RowCase usual;
  bool shelf = false;
};

// How far each of a row's cases (`row`, the innermost first) lies outward of its place in the grid
// (millimetres, to `offsets`, as many as both hold): each after the first as far from the one before as
// the grid's pitch, and further by as much more as the two need than two of the setting's cases; on a
// shelf, the first's inner side where the setting's case has it (or further out).
void row_offsets(std::span<const RowCase> row, const RowGrid& grid, std::span<float> offsets) noexcept;

}  // namespace foc::video::layout
