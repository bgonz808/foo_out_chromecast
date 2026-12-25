#include "core/video/layout/case_spacing.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <span>

namespace foc::video::layout {
namespace {

constexpr float kHalf = 0.5F;
constexpr float kSameTurn = 1e-4F;  // (radians: turned alike, their slabs parallel)
constexpr float kLeastShare = 1e-3F;

// How far a case reaches along the row either side of its middle (millimetres).
float reach(const RowCase& one, float width) noexcept {
  return ((width * std::fabs(std::cos(one.turn))) + (one.thickness * std::fabs(std::sin(one.turn)))) * kHalf;
}

}  // namespace

float case_pitch(const RowCase& one, const RowCase& other, float width) noexcept {
  if (std::fabs(one.turn - other.turn) >= kSameTurn) {
    return reach(one, width) + reach(other, width) + kCaseClearance;
  }
  // Turned alike, two boxes are apart when they are apart across either face: their slabs' (the
  // thicknesses' halves, along the slabs' normal), or their fronts' (a width, along the fronts).
  const float sine = std::fabs(std::sin(one.turn));
  const float cosine = std::fabs(std::cos(one.turn));
  float pitch = std::numeric_limits<float>::max();
  if (sine > kLeastShare) {
    pitch = std::min(pitch, ((one.thickness + other.thickness) * kHalf) / sine);
  }
  if (cosine > kLeastShare) {
    pitch = std::min(pitch, width / cosine);
  }
  return pitch + kCaseClearance;
}

float shelf_share(const RowCase& usual, float width) noexcept {
  return width > 0.0F ? case_pitch(usual, usual, width) / width : 0.0F;
}

void row_offsets(std::span<const RowCase> row, const RowGrid& grid, std::span<float> offsets) noexcept {
  const std::size_t count = std::min(row.size(), offsets.size());
  if (count == 0) {
    return;
  }
  // (What the grid already gives a pair: its pitch, or what two of the setting's cases need if that is
  // more - the setting's own look, whatever it is, kept.)
  const float given = std::max(grid.pitch, case_pitch(grid.usual, grid.usual, grid.width));
  offsets[0] = grid.shelf ? std::max(0.0F, reach(row[0], grid.width) - reach(grid.usual, grid.width)) : 0.0F;
  for (std::size_t at = 1; at < count; ++at) {
    offsets[at] = offsets[at - 1] + std::max(0.0F, case_pitch(row[at - 1], row[at], grid.width) - given);
  }
}

}  // namespace foc::video::layout
