#include "core/video/layout/case_view.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <tuple>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/case_motion.h"
#include "core/video/layout/jewel_case.h"

namespace foc::video::layout {
namespace {

// The view's depth range: the case's half diagonal, and a little more, either side of its middle.
constexpr float kDepthRoom = 1.1F;
// Poses tried for a tile, each way on each axis; and the tile's margin (pixels, and of its size).
constexpr int kPoseSteps = 5;
constexpr float kTileMargin = 2.0F;
constexpr float kTileShare = 0.01F;
constexpr float kHalf = 0.5F;
constexpr float kClipSpan = 2.0F;  // clip space, -1 to 1 each way

// The rotation's rows: where it takes x, y and z (v' = v R for row vectors).
using Rotation = std::array<Vec3, 3>;

Vec3 turned(const CasePose& pose, Vec3 point) noexcept {
  const float turn_cos = std::cos(pose.turn);
  const float turn_sin = std::sin(pose.turn);
  const float tip_cos = std::cos(pose.tip);
  const float tip_sin = std::sin(pose.tip);
  const float roll_cos = std::cos(pose.roll);
  const float roll_sin = std::sin(pose.roll);
  // Turned about the upright axis (+: the hinge side, x < 0 from the middle, comes forward)...
  const float x1 = (point.x * turn_cos) - (point.z * turn_sin);
  const float z1 = (point.x * turn_sin) + (point.z * turn_cos);
  // ...tipped about the sideways axis (+: the top, y < 0, goes away)...
  const float y2 = (point.y * tip_cos) + (z1 * tip_sin);
  const float z2 = (z1 * tip_cos) - (point.y * tip_sin);
  // ...rolled about the view's axis (+: clockwise on the screen, y down).
  return Vec3{.x = (x1 * roll_cos) - (y2 * roll_sin), .y = (x1 * roll_sin) + (y2 * roll_cos), .z = z2};
}

Rotation rotation(const CasePose& pose) noexcept {
  return Rotation{turned(pose, Vec3{.x = 1.0F}), turned(pose, Vec3{.y = 1.0F}),
                  turned(pose, Vec3{.z = 1.0F})};
}

Vec3 middle_of(const CaseShape& shape) noexcept {
  const Vec3 size = case_size(shape);
  return Vec3{.x = size.x * kHalf, .y = size.y * kHalf, .z = size.z * kHalf};
}

float half_diagonal(const CaseShape& shape) noexcept {
  const Vec3 size = case_size(shape);
  return std::sqrt((size.x * size.x) + (size.y * size.y) + (size.z * size.z)) * kHalf;
}

std::array<Vec3, 8> corners(const CaseShape& shape) noexcept {
  const Vec3 size = case_size(shape);
  std::array<Vec3, 8> made{};
  for (std::size_t at = 0; at < made.size(); ++at) {
    made.at(at) = Vec3{.x = (at & 1U) != 0 ? size.x : 0.0F,
                       .y = (at & 2U) != 0 ? size.y : 0.0F,
                       .z = (at & 4U) != 0 ? size.z : 0.0F};
  }
  return made;
}

void widen(Box& box, const Seen& seen) noexcept {
  box.left = std::min(box.left, seen.x);
  box.right = std::max(box.right, seen.x);
  box.top = std::min(box.top, seen.y);
  box.bottom = std::max(box.bottom, seen.y);
}

constexpr Box kNothing{.left = 1e9F, .top = 1e9F, .right = -1e9F, .bottom = -1e9F};

}  // namespace

CaseFrame case_frame(const CaseShape& shape, const Box& slot) noexcept {
  const float width = std::max(shape.width, 1.0F);
  return CaseFrame{.scale = slot.width() / width,
                   .centre_x = (slot.left + slot.right) * kHalf,
                   .centre_y = (slot.top + slot.bottom) * kHalf,
                   .distance = kViewDistance * width};
}

Seen project(const CaseShape& shape, const CaseFrame& frame, const CasePose& pose, Vec3 point) noexcept {
  const Vec3 middle = middle_of(shape);
  const Vec3 seen =
      turned(pose, Vec3{.x = point.x - middle.x, .y = point.y - middle.y, .z = point.z - middle.z});
  const float depth = seen.z + frame.distance;
  const float perspective = frame.distance / std::max(depth, 1.0F);
  return Seen{.x = frame.centre_x + (frame.scale * seen.x * perspective),
              .y = frame.centre_y + (frame.scale * seen.y * perspective),
              .depth = depth};
}

Box case_bounds(const CaseShape& shape, const CaseFrame& frame, const CasePose& pose) noexcept {
  Box bounds = kNothing;
  for (const Vec3& corner : corners(shape)) {
    widen(bounds, project(shape, frame, pose, corner));
  }
  return bounds;
}

CaseOutline case_outline(const CaseShape& shape, const CaseFrame& frame, const CasePose& pose) noexcept {
  // The corners seen, then their hull (Andrew's monotone chain): the lower chain, then the upper.
  using Point = CaseOutline::Point;
  std::array<Point, CaseOutline::kMostPoints> seen{};
  const std::array<Vec3, 8> all = corners(shape);
  for (std::size_t at = 0; at < all.size(); ++at) {
    const Seen point = project(shape, frame, pose, all.at(at));
    seen.at(at) = Point{.x = point.x, .y = point.y};
  }
  std::ranges::sort(seen, [](const Point& one, const Point& other) {
    return std::tie(one.x, one.y) < std::tie(other.x, other.y);
  });
  // (> 0: a, b, c turn one way; the hull keeps only those turns.)
  const auto turn = [](const Point& first, const Point& second, const Point& third) {
    return ((second.x - first.x) * (third.y - first.y)) - ((second.y - first.y) * (third.x - first.x));
  };
  std::array<Point, (2 * CaseOutline::kMostPoints) + 1> hull{};
  std::size_t count = 0;
  for (const Point& point : seen) {  // the lower chain
    while (count >= 2 && turn(hull.at(count - 2), hull.at(count - 1), point) <= 0.0F) {
      --count;
    }
    hull.at(count++) = point;
  }
  const std::size_t lower = count + 1;
  for (std::size_t at = seen.size() - 1; at-- > 0;) {  // the upper chain
    while (count >= lower && turn(hull.at(count - 2), hull.at(count - 1), seen.at(at)) <= 0.0F) {
      --count;
    }
    hull.at(count++) = seen.at(at);
  }
  CaseOutline outline;
  outline.count = std::min(count - 1, CaseOutline::kMostPoints);  // (the last is the first again)
  std::copy_n(hull.begin(), outline.count, outline.points.begin());
  return outline;
}

Box case_tile(const CaseShape& shape, const CaseFrame& frame, const CasePose& rest,
              const CasePose& reach) noexcept {
  Box tile = kNothing;
  const auto step = [](float middle, float most, int at) {
    const float share = static_cast<float>(at) / static_cast<float>(kPoseSteps - 1);  // 0 - 1
    return middle + (most * ((share * kClipSpan) - 1.0F));  // rest - most to rest + most
  };
  for (int turn = 0; turn < kPoseSteps; ++turn) {
    for (int tip = 0; tip < kPoseSteps; ++tip) {
      for (int roll = 0; roll < kPoseSteps; ++roll) {
        const CasePose pose{.turn = step(rest.turn, reach.turn, turn),
                            .tip = step(rest.tip, reach.tip, tip),
                            .roll = step(rest.roll, reach.roll, roll)};
        const Box bounds = case_bounds(shape, frame, pose);
        tile.left = std::min(tile.left, bounds.left);
        tile.top = std::min(tile.top, bounds.top);
        tile.right = std::max(tile.right, bounds.right);
        tile.bottom = std::max(tile.bottom, bounds.bottom);
      }
    }
  }
  const float margin_x = kTileMargin + (kTileShare * tile.width());
  const float margin_y = kTileMargin + (kTileShare * tile.height());
  return Box{.left = std::floor(tile.left - margin_x),
             .top = std::floor(tile.top - margin_y),
             .right = std::ceil(tile.right + margin_x),
             .bottom = std::ceil(tile.bottom + margin_y)};
}

CaseMatrices case_matrices(const CaseShape& shape, const CaseFrame& frame, const CasePose& pose,
                           const Box& tile) noexcept {
  const Vec3 middle = middle_of(shape);
  const Rotation rows = rotation(pose);
  const float distance = frame.distance;
  CaseMatrices made;
  // The view: the middle to the origin, turned, then the camera's distance away along +z.
  Matrix4& view = made.to_view;
  for (std::size_t row = 0; row < 3; ++row) {
    view.at((row * 4) + 0) = rows.at(row).x;
    view.at((row * 4) + 1) = rows.at(row).y;
    view.at((row * 4) + 2) = rows.at(row).z;
    view.at((row * 4) + 3) = 0.0F;
  }
  const Vec3 moved{
      .x = -((middle.x * rows[0].x) + (middle.y * rows[1].x) + (middle.z * rows[2].x)),
      .y = -((middle.x * rows[0].y) + (middle.y * rows[1].y) + (middle.z * rows[2].y)),
      .z = -((middle.x * rows[0].z) + (middle.y * rows[1].z) + (middle.z * rows[2].z)) + distance};
  constexpr std::size_t kLastRow = 12;
  view.at(kLastRow + 0) = moved.x;
  view.at(kLastRow + 1) = moved.y;
  view.at(kLastRow + 2) = moved.z;
  view.at(kLastRow + 3) = 1.0F;

  // The view into the tile's clip space: pixels as project() has them, depth across the case.
  const float width = std::max(tile.width(), 1.0F);
  const float height = std::max(tile.height(), 1.0F);
  const float reach = half_diagonal(shape) * kDepthRoom;
  const float near_plane = std::max(distance - reach, 1.0F);
  const float far_plane = distance + reach;
  const float depth_scale = far_plane / ((far_plane - near_plane) * distance);
  Matrix4 clip{};
  const auto at = [&clip](std::size_t row, std::size_t column) -> float& {
    return clip.at((row * 4) + column);
  };
  constexpr std::size_t kX = 0;
  constexpr std::size_t kY = 1;
  constexpr std::size_t kZ = 2;  // (in: the view's depth; out: the clip's depth)
  constexpr std::size_t kW = 3;  // (in: the constant 1; out: the perspective's divisor)
  at(kX, kX) = kClipSpan * frame.scale / width;
  at(kY, kY) = -kClipSpan * frame.scale / height;
  at(kZ, kX) = ((kClipSpan * (frame.centre_x - tile.left) / width) - 1.0F) / distance;
  at(kZ, kY) = (1.0F - (kClipSpan * (frame.centre_y - tile.top) / height)) / distance;
  at(kZ, kZ) = depth_scale;
  at(kZ, kW) = 1.0F / distance;
  at(kW, kZ) = -near_plane * depth_scale;
  // to_clip = to_view x clip.
  for (std::size_t row = 0; row < 4; ++row) {
    for (std::size_t column = 0; column < 4; ++column) {
      float sum = 0.0F;
      for (std::size_t inner = 0; inner < 4; ++inner) {
        sum += view.at((row * 4) + inner) * clip.at((inner * 4) + column);
      }
      made.to_clip.at((row * 4) + column) = sum;
    }
  }
  return made;
}

}  // namespace foc::video::layout
