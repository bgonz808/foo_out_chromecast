// How a jewel case is seen in its slot (layout C's 3D style): a camera straight in front of it, a
// few case widths away; unturned, the case is as wide as the slot's square - where the flat style
// puts the cover - and centred in it, so that its clear hinge strip never reaches into the text or
// the next slot. Each case is drawn into a tile of its own (the slot's square widened to hold the
// case in every pose it can take), then set into the picture. Pure, unit tested.
#pragma once

#include <array>
#include <cstddef>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/case_motion.h"
#include "core/video/layout/jewel_case.h"

namespace foc::video::layout {

// The camera, this many case widths in front of the case's middle.
inline constexpr float kViewDistance = 4.0F;

// A 4 x 4 matrix for row vectors (v' = v M), rows first: HLSL's row_major float4x4 with mul(v, M).
using Matrix4 = std::array<float, 16>;

// Where a case is seen: target pixels a millimetre at its middle's depth, where its middle is in
// the target (pixels), the camera's distance from it (millimetres).
struct CaseFrame {
  float scale = 1.0F;
  float centre_x = 0.0F;
  float centre_y = 0.0F;
  float distance = 1.0F;
};

// For a case as wide as `slot` (target pixels), centred in it, when unturned.
[[nodiscard]] CaseFrame case_frame(const CaseShape& shape, const Box& slot) noexcept;

// A point of the case (millimetres) in `pose`, seen: target pixels, and its distance along the view.
struct Seen {
  float x = 0.0F;
  float y = 0.0F;
  float depth = 0.0F;
};
[[nodiscard]] Seen project(const CaseShape& shape, const CaseFrame& frame, const CasePose& pose,
                           Vec3 point) noexcept;

// What the case covers in `pose` (target pixels): its bounding box's corners, seen.
[[nodiscard]] Box case_bounds(const CaseShape& shape, const CaseFrame& frame, const CasePose& pose) noexcept;

// The case's outline in `pose` (target pixels): the convex hull of its corners, seen, in order round
// it (a box shows at most six of its eight). Its shadow is cast from this, so that the shadow turns,
// tips and moves with the case.
struct CaseOutline {
  struct Point {
    float x = 0.0F;
    float y = 0.0F;
  };
  static constexpr std::size_t kMostPoints = 8;
  std::array<Point, kMostPoints> points{};
  std::size_t count = 0;
};
[[nodiscard]] CaseOutline case_outline(const CaseShape& shape, const CaseFrame& frame,
                                       const CasePose& pose) noexcept;

// The tile for a case at `rest` moving at most `reach` each way: every pose between projects inside
// it (whole target pixels).
[[nodiscard]] Box case_tile(const CaseShape& shape, const CaseFrame& frame, const CasePose& rest,
                            const CasePose& reach) noexcept;

// The shader's matrices for `pose`: the case (millimetres) into `tile`'s clip space, and into the
// view (the camera at the origin, looking along +z, y down).
struct CaseMatrices {
  Matrix4 to_clip{};
  Matrix4 to_view{};
};
[[nodiscard]] CaseMatrices case_matrices(const CaseShape& shape, const CaseFrame& frame, const CasePose& pose,
                                         const Box& tile) noexcept;

}  // namespace foc::video::layout
