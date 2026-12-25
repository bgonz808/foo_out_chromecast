#include "core/video/layout/case_view.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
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

// The convex hull of `points` in order round it (Andrew's monotone chain: the lower chain, then the
// upper), moved to their front; how many it keeps.
template <typename Point, std::size_t Count>
std::size_t hull_of(std::array<Point, Count>& points) noexcept {
  std::ranges::sort(points, [](const Point& one, const Point& other) {
    return std::tie(one.x, one.y) < std::tie(other.x, other.y);
  });
  // (> 0: a, b, c turn one way; the hull keeps only those turns.)
  const auto turn = [](const Point& first, const Point& second, const Point& third) {
    return ((second.x - first.x) * (third.y - first.y)) - ((second.y - first.y) * (third.x - first.x));
  };
  std::array<Point, (2 * Count) + 1> hull{};
  std::size_t count = 0;
  for (const Point& point : points) {  // the lower chain
    while (count >= 2 && turn(hull.at(count - 2), hull.at(count - 1), point) <= 0.0F) {
      --count;
    }
    hull.at(count++) = point;
  }
  const std::size_t lower = count + 1;
  for (std::size_t at = points.size() - 1; at-- > 0;) {  // the upper chain
    while (count >= lower && turn(hull.at(count - 2), hull.at(count - 1), points.at(at)) <= 0.0F) {
      --count;
    }
    hull.at(count++) = points.at(at);
  }
  const std::size_t kept = std::min(count - 1, Count);  // (the last is the first again)
  std::copy_n(hull.begin(), kept, points.begin());
  return kept;
}

// Each pose of a case at `rest` moving at most `reach` each way, a few steps on each axis.
template <typename Each>
void each_pose(const CasePose& rest, const CasePose& reach, const Each& each) {
  const auto step = [](float middle, float most, int at) {
    const float share = static_cast<float>(at) / static_cast<float>(kPoseSteps - 1);  // 0 - 1
    return middle + (most * ((share * kClipSpan) - 1.0F));  // rest - most to rest + most
  };
  for (int turn = 0; turn < kPoseSteps; ++turn) {
    for (int tip = 0; tip < kPoseSteps; ++tip) {
      for (int roll = 0; roll < kPoseSteps; ++roll) {
        each(CasePose{.turn = step(rest.turn, reach.turn, turn),
                      .tip = step(rest.tip, reach.tip, tip),
                      .roll = step(rest.roll, reach.roll, roll)});
      }
    }
  }
}

void widen(Box& box, const Seen& seen) noexcept {
  box.left = std::min(box.left, seen.x);
  box.right = std::max(box.right, seen.x);
  box.top = std::min(box.top, seen.y);
  box.bottom = std::max(box.bottom, seen.y);
}

constexpr Box kNothing{.left = 1e9F, .top = 1e9F, .right = -1e9F, .bottom = -1e9F};

}  // namespace

Vec3 posed(const CasePose& pose, Vec3 point) noexcept {
  return turned(pose, point);
}

CaseFrame case_frame(const CaseShape& shape, const Box& slot, const CaseEye& eye) noexcept {
  constexpr float kLeastScale = 1e-6F;  // (an empty slot: no case to see)
  const float scale = slot.width() / std::max(shape.width, 1.0F);
  return CaseFrame{.scale = scale,
                   .centre_x = (slot.left + slot.right) * kHalf,
                   .centre_y = (slot.top + slot.bottom) * kHalf,
                   .distance = eye.distance / std::max(scale, kLeastScale),
                   .eye_x = eye.x,
                   .eye_y = eye.y};
}

CaseFrame case_frame(const CaseShape& shape, const Box& slot) noexcept {
  const float width = std::max(shape.width, 1.0F);
  const float centre_x = (slot.left + slot.right) * kHalf;
  const float centre_y = (slot.top + slot.bottom) * kHalf;
  return CaseFrame{.scale = slot.width() / width,
                   .centre_x = centre_x,
                   .centre_y = centre_y,
                   .distance = kViewDistance * width,
                   .eye_x = centre_x,
                   .eye_y = centre_y};
}

CaseFrame standing_frame(const CaseShape& shape, const Box& slot, const CaseEye& eye,
                         const CasePose& rest) noexcept {
  CaseFrame frame = case_frame(shape, slot, eye);
  // Moved, its seen foot moves a little more or less (as far as its lowest corner's depth says): moved
  // once, then by what the first move showed.
  const float first = case_bounds(shape, frame, rest).bottom;
  const float moved = slot.bottom - first;
  frame.centre_y += moved;
  const float second = case_bounds(shape, frame, rest).bottom;
  constexpr float kLeastResponse = 1e-3F;
  const float response = (second - first) / moved;
  if (std::fabs(moved) > kLeastResponse && response > kLeastResponse) {
    frame.centre_y += (slot.bottom - second) / response;
  }
  return frame;
}

float seen_share(const CaseShape& shape, const CasePose& rest, const BandShape& band) noexcept {
  // First as tall as its middle plane, then as each pass's cases are seen: larger slots, the camera a
  // little nearer to them (the share settles within a pass or two).
  constexpr int kPasses = 3;
  const CaseEye eye = picture_eye(1.0F);
  BandShape fitted = band;
  fitted.cases = true;
  float share = shape.height / std::max(shape.width, 1.0F);
  for (int pass = 0; pass < kPasses; ++pass) {
    fitted.seen = share;
    const BandGeometry geometry = band_geometry(fitted);
    if (geometry.slots == 0 || !(geometry.cell > 0.0F)) {
      return share;
    }
    float tallest = 0.0F;
    for (std::uint32_t row = 0; row < geometry.rows; ++row) {  // (the nearest column's)
      const Box& slot = geometry.history.at(row);
      tallest = std::max(tallest, case_bounds(shape, standing_frame(shape, slot, eye, rest), rest).height());
    }
    share = tallest / geometry.cell;
  }
  return share;
}

Seen project(const CaseShape& shape, const CaseFrame& frame, const CasePose& pose, Vec3 point) noexcept {
  const Vec3 middle = middle_of(shape);
  const Vec3 seen =
      turned(pose, Vec3{.x = point.x - middle.x, .y = point.y - middle.y, .z = point.z - middle.z});
  const float depth = seen.z + frame.distance;
  const float perspective = frame.distance / std::max(depth, 1.0F);
  // (From the eye: the middle's place off it and the point's off the middle, both shrunk with depth.)
  return Seen{.x = frame.eye_x + ((frame.centre_x - frame.eye_x + (frame.scale * seen.x)) * perspective),
              .y = frame.eye_y + ((frame.centre_y - frame.eye_y + (frame.scale * seen.y)) * perspective),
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
  // The corners seen, then their hull.
  using Point = CaseOutline::Point;
  std::array<Point, CaseOutline::kMostPoints> seen{};
  const std::array<Vec3, 8> all = corners(shape);
  for (std::size_t at = 0; at < all.size(); ++at) {
    const Seen point = project(shape, frame, pose, all.at(at));
    seen.at(at) = Point{.x = point.x, .y = point.y};
  }
  CaseOutline outline;
  outline.count = hull_of(seen);
  outline.points = seen;
  return outline;
}

CaseOutline inset_outline(const CaseOutline& outline, float by) noexcept {
  using Point = CaseOutline::Point;
  const std::size_t count = outline.count;
  if (count < 3 || count > CaseOutline::kMostPoints) {
    return {};
  }
  const auto cross = [](Point one, Point other) { return (one.x * other.y) - (one.y * other.x); };
  const auto at = [&outline](std::size_t index) { return outline.points.at(index); };
  float area = 0.0F;
  for (std::size_t index = 0; index < count; ++index) {
    area += cross(at(index), at((index + 1) % count));
  }
  // Each edge's way along it, and its line moved in (the inside on its left when the area is positive).
  std::array<Point, CaseOutline::kMostPoints> way{};
  std::array<Point, CaseOutline::kMostPoints> moved{};
  for (std::size_t index = 0; index < count; ++index) {
    const Point from = at(index);
    const Point to = at((index + 1) % count);
    const float length = std::hypot(to.x - from.x, to.y - from.y);
    constexpr float kShortest = 1e-4F;  // an edge shorter than this has no direction
    if (!(length > kShortest)) {
      return {};
    }
    const Point along{.x = (to.x - from.x) / length, .y = (to.y - from.y) / length};
    const Point in = area > 0.0F ? Point{.x = -along.y, .y = along.x} : Point{.x = along.y, .y = -along.x};
    way.at(index) = along;
    moved.at(index) = Point{.x = from.x + (in.x * by), .y = from.y + (in.y * by)};
  }
  CaseOutline made;
  made.count = count;
  for (std::size_t index = 0; index < count; ++index) {
    // Where the edge before, moved in, meets this one moved in.
    const std::size_t before = (index + count - 1) % count;
    const float turn = cross(way.at(before), way.at(index));
    const Point gap{.x = moved.at(index).x - moved.at(before).x, .y = moved.at(index).y - moved.at(before).y};
    constexpr float kParallel = 1e-6F;  // edges this nearly parallel: no corner between them
    const float along = std::abs(turn) > kParallel ? cross(gap, way.at(index)) / turn : 0.0F;
    made.points.at(index) = std::abs(turn) > kParallel
                                ? Point{.x = moved.at(before).x + (way.at(before).x * along),
                                        .y = moved.at(before).y + (way.at(before).y * along)}
                                : moved.at(index);
  }
  // Moved in too far, an edge turns back on itself: nothing is left.
  for (std::size_t index = 0; index < count; ++index) {
    const Point from = made.points.at(index);
    const Point to = made.points.at((index + 1) % count);
    if (((to.x - from.x) * way.at(index).x) + ((to.y - from.y) * way.at(index).y) <= 0.0F) {
      return {};
    }
  }
  return made;
}

CaseShadow case_shadow(const CaseShape& shape, const CaseFrame& frame, const CasePose& pose,
                       const WallLight& light) noexcept {
  CaseShadow shadow;
  // The corners turned about the case's middle; the wall a gap past the farthest.
  const Vec3 middle = middle_of(shape);
  const std::array<Vec3, 8> all = corners(shape);
  float farthest = -std::numeric_limits<float>::max();
  float nearest = std::numeric_limits<float>::max();
  for (std::size_t at = 0; at < all.size(); ++at) {
    const Vec3& corner = all.at(at);
    shadow.box.at(at) =
        turned(pose, Vec3{.x = corner.x - middle.x, .y = corner.y - middle.y, .z = corner.z - middle.z});
    farthest = std::max(farthest, shadow.box.at(at).z);
    nearest = std::min(nearest, shadow.box.at(at).z);
  }
  const float wall = farthest + light.gap;
  const float perspective = frame.distance / std::max(wall + frame.distance, 1.0F);
  shadow.pixels_a_millimetre = frame.scale * perspective;
  shadow.wall = wall;
  shadow.centre_x = frame.centre_x;
  shadow.centre_y = frame.centre_y;
  shadow.wall_x = frame.eye_x + ((frame.centre_x - frame.eye_x) * perspective);
  shadow.wall_y = frame.eye_y + ((frame.centre_y - frame.eye_y) * perspective);
  shadow.eye_x = frame.eye_x;
  shadow.eye_y = frame.eye_y;
  shadow.scale = frame.scale;
  shadow.standing = wall - nearest;
  shadow.footprint = kNothing;
  for (const Vec3& corner : shadow.box) {
    widen(shadow.footprint, Seen{.x = shadow.wall_x + (corner.x * shadow.pixels_a_millimetre),
                                 .y = shadow.wall_y + (corner.y * shadow.pixels_a_millimetre)});
  }
  // The light's way, from it past the case to the wall (z grows away from the camera). From beside or
  // behind, the case's shadow would fall far along the wall or not on it: none.
  const Vec3& toward_light = light.toward;
  const float length = std::sqrt((toward_light.x * toward_light.x) + (toward_light.y * toward_light.y) +
                                 (toward_light.z * toward_light.z));
  constexpr float kLeastToward = 0.05F;
  const Vec3 way{.x = -toward_light.x / length, .y = -toward_light.y / length, .z = -toward_light.z / length};
  if (!(length > 0.0F) || way.z < kLeastToward) {
    return shadow;
  }
  const std::array<Vec3, 8>& turned_corners = shadow.box;
  // Each corner carried along the light to the wall, seen there.
  std::array<CaseShadow::Point, CaseShadow::kMostPoints> fallen{};
  for (std::size_t at = 0; at < turned_corners.size(); ++at) {
    const Vec3& corner = turned_corners.at(at);
    const float travel = (wall - corner.z) / way.z;
    fallen.at(at) =
        CaseShadow::Point{.x = shadow.wall_x + ((corner.x + (travel * way.x)) * shadow.pixels_a_millimetre),
                          .y = shadow.wall_y + ((corner.y + (travel * way.y)) * shadow.pixels_a_millimetre),
                          .travel = travel};
  }
  shadow.count = hull_of(fallen);
  shadow.points = fallen;
  return shadow;
}

float box_occlusion(const std::array<Vec3, 8>& box, Vec3 point, Vec3 normal) noexcept {
  return faces_occlusion(box, point, normal, kBoxFaces);
}

float broad_occlusion(const std::array<Vec3, 8>& box, Vec3 point, Vec3 normal) noexcept {
  return faces_occlusion(box, point, normal, std::span(kBoxFaces).last(2));
}

float faces_occlusion(const std::array<Vec3, 8>& box, Vec3 point, Vec3 normal,
                      std::span<const std::array<std::size_t, 4>> faces) noexcept {
  constexpr float kQuarter = 0.25F;
  constexpr float kEighth = 0.125F;
  constexpr float kTiny = 1e-12F;
  constexpr float kTurn = 6.2831853F;  // (a whole turn: the form factor's 2 pi)
  const auto toward = [&point](const Vec3& corner) {
    const Vec3 way{.x = corner.x - point.x, .y = corner.y - point.y, .z = corner.z - point.z};
    const float length = std::sqrt((way.x * way.x) + (way.y * way.y) + (way.z * way.z));
    return length > 0.0F ? Vec3{.x = way.x / length, .y = way.y / length, .z = way.z / length} : Vec3{};
  };
  // An edge's part, seen from the point (unit `one` to `other`): its angle, by how squarely its plane
  // with the point faces the surface's normal.
  const auto edge = [&normal](const Vec3& one, const Vec3& other) {
    const Vec3 across{.x = (one.y * other.z) - (one.z * other.y),
                      .y = (one.z * other.x) - (one.x * other.z),
                      .z = (one.x * other.y) - (one.y * other.x)};
    const float length = std::sqrt((across.x * across.x) + (across.y * across.y) + (across.z * across.z));
    if (!(length > kTiny)) {
      return 0.0F;
    }
    const float cosine = std::clamp((one.x * other.x) + (one.y * other.y) + (one.z * other.z), -1.0F, 1.0F);
    return std::acos(cosine) * ((normal.x * across.x) + (normal.y * across.y) + (normal.z * across.z)) /
           length;
  };
  Vec3 middle;
  for (const Vec3& corner : box) {
    middle = Vec3{.x = middle.x + (corner.x * kEighth),
                  .y = middle.y + (corner.y * kEighth),
                  .z = middle.z + (corner.z * kEighth)};
  }
  float total = 0.0F;
  for (const std::array<std::size_t, 4>& face : faces) {
    Vec3 centre;
    for (const std::size_t at : face) {
      centre = Vec3{.x = centre.x + (box.at(at).x * kQuarter),
                    .y = centre.y + (box.at(at).y * kQuarter),
                    .z = centre.z + (box.at(at).z * kQuarter)};
    }
    // Only the faces turned toward the point (outward: from the box's middle through the face's).
    const float facing = ((centre.x - middle.x) * (point.x - centre.x)) +
                         ((centre.y - middle.y) * (point.y - centre.y)) +
                         ((centre.z - middle.z) * (point.z - centre.z));
    const bool over = std::ranges::all_of(face, [&](std::size_t at) {
      return ((box.at(at).x - point.x) * normal.x) + ((box.at(at).y - point.y) * normal.y) +
                 ((box.at(at).z - point.z) * normal.z) >
             0.0F;
    });
    if (!(facing > 0.0F) || !over) {
      continue;
    }
    float sum = 0.0F;
    for (std::size_t at = 0; at < face.size(); ++at) {
      sum += edge(toward(box.at(face.at(at))), toward(box.at(face.at((at + 1) % face.size()))));
    }
    total += std::fabs(sum);
  }
  return std::min(1.0F, total / kTurn);
}

float wall_occlusion(const CaseShadow& shadow, float across, float down) noexcept {
  if (!(shadow.pixels_a_millimetre > 0.0F)) {
    return 0.0F;
  }
  return box_occlusion(shadow.box,
                       Vec3{.x = (across - shadow.wall_x) / shadow.pixels_a_millimetre,
                            .y = (down - shadow.wall_y) / shadow.pixels_a_millimetre,
                            .z = shadow.wall},
                       kFacingCamera);
}

std::array<Vec3, 8> neighbor_box(const CaseShadow& self, const CaseShadow& other, float distance) noexcept {
  std::array<Vec3, 8> made{};
  if (!(self.scale > 0.0F)) {
    return made;
  }
  // (Each case's middle at the camera's distance, all of them in one plane; the view's origin the camera,
  // straight in front of the eye's point.)
  const float scale = other.scale / self.scale;
  const float across = (other.centre_x - self.eye_x) / self.scale;
  const float down = (other.centre_y - self.eye_y) / self.scale;
  for (std::size_t at = 0; at < made.size(); ++at) {
    const Vec3& corner = other.box.at(at);
    made.at(at) = Vec3{
        .x = across + (corner.x * scale), .y = down + (corner.y * scale), .z = distance + (corner.z * scale)};
  }
  return made;
}

BoxSilhouette box_silhouette(const std::array<Vec3, 8>& box, Vec3 toward_light) noexcept {
  BoxSilhouette made;
  const float length = std::sqrt((toward_light.x * toward_light.x) + (toward_light.y * toward_light.y) +
                                 (toward_light.z * toward_light.z));
  if (!(length > 0.0F)) {
    return made;
  }
  const Vec3 toward{.x = toward_light.x / length, .y = toward_light.y / length, .z = toward_light.z / length};
  // The plane's axes: across, square to the light and the view's upright (or, light from straight
  // above or below, its x), then down, square to both.
  constexpr float kNearlyUpright = 0.9F;
  const Vec3 helper = std::fabs(toward.y) < kNearlyUpright ? Vec3{.y = 1.0F} : Vec3{.x = 1.0F};
  Vec3 across{.x = (helper.y * toward.z) - (helper.z * toward.y),
              .y = (helper.z * toward.x) - (helper.x * toward.z),
              .z = (helper.x * toward.y) - (helper.y * toward.x)};
  const float across_length =
      std::sqrt((across.x * across.x) + (across.y * across.y) + (across.z * across.z));
  across = Vec3{.x = across.x / across_length, .y = across.y / across_length, .z = across.z / across_length};
  const Vec3 down{.x = (toward.y * across.z) - (toward.z * across.y),
                  .y = (toward.z * across.x) - (toward.x * across.z),
                  .z = (toward.x * across.y) - (toward.y * across.x)};
  std::array<BoxSilhouette::Point, 8> seen{};
  for (std::size_t at = 0; at < box.size(); ++at) {
    const Vec3& corner = box.at(at);
    seen.at(at) =
        BoxSilhouette::Point{.x = (corner.x * across.x) + (corner.y * across.y) + (corner.z * across.z),
                             .y = (corner.x * down.x) + (corner.y * down.y) + (corner.z * down.z),
                             .along = (corner.x * toward.x) + (corner.y * toward.y) + (corner.z * toward.z)};
  }
  made.count = hull_of(seen);
  made.points = seen;
  made.across = across;
  made.down = down;
  made.toward = toward;
  made.middle = Vec3{.x = (box[0].x + box[7].x) * kHalf,
                     .y = (box[0].y + box[7].y) * kHalf,
                     .z = (box[0].z + box[7].z) * kHalf};
  constexpr std::array<std::size_t, 3> kAlong{1, 2, 4};  // (the corner one step along x, y, z from the first)
  for (std::size_t axis = 0; axis < kAlong.size(); ++axis) {
    const Vec3& step = box.at(kAlong.at(axis));
    const Vec3 edge{.x = step.x - box[0].x, .y = step.y - box[0].y, .z = step.z - box[0].z};
    const float size = std::sqrt((edge.x * edge.x) + (edge.y * edge.y) + (edge.z * edge.z));
    made.axes.at(axis) =
        size > 0.0F ? Vec3{.x = edge.x / size, .y = edge.y / size, .z = edge.z / size} : Vec3{};
    made.half.at(axis) = size * kHalf;
  }
  return made;
}

float light_past(const BoxSilhouette& silhouette, Vec3 point, float spread) noexcept {
  constexpr std::size_t kLeast = 3;
  if (silhouette.count < kLeast) {
    return 1.0F;
  }
  const auto dot = [](const Vec3& one, const Vec3& other) {
    return (one.x * other.x) + (one.y * other.y) + (one.z * other.z);
  };
  const float on_across = dot(point, silhouette.across);
  const float on_down = dot(point, silhouette.down);
  const float along = dot(point, silhouette.toward);
  // The nearest edge (how far, and how far toward the light the silhouette's edge lies there); inside
  // by how many edges a line from the point crosses.
  float nearest = std::numeric_limits<float>::max();
  float edge_along = 0.0F;
  bool inside = false;
  std::size_t before = silhouette.count - 1;
  for (std::size_t at = 0; at < silhouette.count; ++at) {
    const BoxSilhouette::Point& here = silhouette.points.at(at);
    const BoxSilhouette::Point& there = silhouette.points.at(before);
    const float edge_x = there.x - here.x;
    const float edge_y = there.y - here.y;
    const float from_x = on_across - here.x;
    const float from_y = on_down - here.y;
    const float span = (edge_x * edge_x) + (edge_y * edge_y);
    const float share =
        span > 0.0F ? std::clamp(((from_x * edge_x) + (from_y * edge_y)) / span, 0.0F, 1.0F) : 0.0F;
    const float off_x = from_x - (edge_x * share);
    const float off_y = from_y - (edge_y * share);
    const float distance = (off_x * off_x) + (off_y * off_y);
    if (distance < nearest) {
      nearest = distance;
      edge_along = here.along + ((there.along - here.along) * share);
    }
    if ((here.y > on_down) != (there.y > on_down) &&
        on_across < here.x + ((on_down - here.y) * edge_x / edge_y)) {
      inside = !inside;
    }
    before = at;
  }
  float travel = edge_along - along;
  if (inside) {
    // Where the line from the point along the light meets the box (each pair of faces a slab): the
    // light leaves the box `in` past the point; none of it is toward the light when `out` < 0.
    float in = -std::numeric_limits<float>::max();
    float out = std::numeric_limits<float>::max();
    constexpr float kTiny = 1e-6F;
    for (std::size_t axis = 0; axis < silhouette.axes.size(); ++axis) {
      const Vec3& unit = silhouette.axes.at(axis);
      const float at = dot(Vec3{.x = point.x - silhouette.middle.x,
                                .y = point.y - silhouette.middle.y,
                                .z = point.z - silhouette.middle.z},
                           unit);
      const float pace = dot(silhouette.toward, unit);
      const float half = silhouette.half.at(axis);
      if (std::fabs(pace) < kTiny) {
        if (std::fabs(at) > half) {
          return 1.0F;
        }
        continue;
      }
      const float one = (-half - at) / pace;
      const float other = (half - at) / pace;
      in = std::max(in, std::min(one, other));
      out = std::min(out, std::max(one, other));
    }
    if (in > out || out < 0.0F) {
      return 1.0F;
    }
    travel = std::max(in, 0.0F);
  } else if (!(travel > 0.0F)) {
    return 1.0F;
  }
  constexpr float kLeastSoft = 1e-3F;
  const float soft = std::max(spread * travel, kLeastSoft);
  const float signed_distance = (inside ? -1.0F : 1.0F) * std::sqrt(nearest);
  // (smoothstep(-soft, soft, distance): lit outside, dark inside, the edge between - 3 s^2 - 2 s^3.)
  constexpr float kSquared = 3.0F;
  constexpr float kCubed = 2.0F;
  const float share = std::clamp((signed_distance + soft) / (2.0F * soft), 0.0F, 1.0F);
  return share * share * (kSquared - (kCubed * share));
}

float occlusion_reach(const CaseShadow& shadow, const WallLight& light) noexcept {
  // (1 - d / sqrt(d^2 + h^2)) / 2 = floor: d / sqrt(d^2 + h^2) = q, d = q h / sqrt(1 - q^2).
  const float share = 1.0F - (2.0F * std::clamp(light.floor, 1e-4F, 0.49F));
  return std::min(light.most, share * shadow.standing / std::sqrt(1.0F - (share * share)));
}

Box case_shadow_tile(const CaseShape& shape, const CaseFrame& frame, const CasePose& rest,
                     const CasePose& reach, const WallLight& light, float soft_reach) noexcept {
  Box tile = kNothing;
  each_pose(rest, reach, [&](const CasePose& pose) {
    const CaseShadow shadow = case_shadow(shape, frame, pose, light);
    for (std::size_t at = 0; at < shadow.count; ++at) {
      const CaseShadow::Point& point = shadow.points.at(at);
      const float soft = point.travel * soft_reach * shadow.pixels_a_millimetre;
      widen(tile, Seen{.x = point.x - soft, .y = point.y - soft});
      widen(tile, Seen{.x = point.x + soft, .y = point.y + soft});
    }
    const float around = occlusion_reach(shadow, light) * shadow.pixels_a_millimetre;
    widen(tile, Seen{.x = shadow.footprint.left - around, .y = shadow.footprint.top - around});
    widen(tile, Seen{.x = shadow.footprint.right + around, .y = shadow.footprint.bottom + around});
  });
  return tile.left > tile.right ? Box{} : tile;
}

Box case_tile(const CaseShape& shape, const CaseFrame& frame, const CasePose& rest,
              const CasePose& reach) noexcept {
  Box tile = kNothing;
  each_pose(rest, reach, [&](const CasePose& pose) {
    const Box bounds = case_bounds(shape, frame, pose);
    tile.left = std::min(tile.left, bounds.left);
    tile.top = std::min(tile.top, bounds.top);
    tile.right = std::max(tile.right, bounds.right);
    tile.bottom = std::max(tile.bottom, bounds.bottom);
  });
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
  // The view: the middle to the origin, turned, then where it is from the camera: off its eye's point,
  // the camera's distance away along +z.
  Matrix4& view = made.to_view;
  for (std::size_t row = 0; row < 3; ++row) {
    view.at((row * 4) + 0) = rows.at(row).x;
    view.at((row * 4) + 1) = rows.at(row).y;
    view.at((row * 4) + 2) = rows.at(row).z;
    view.at((row * 4) + 3) = 0.0F;
  }
  const Vec3 moved{
      .x = ((frame.centre_x - frame.eye_x) / frame.scale) -
           ((middle.x * rows[0].x) + (middle.y * rows[1].x) + (middle.z * rows[2].x)),
      .y = ((frame.centre_y - frame.eye_y) / frame.scale) -
           ((middle.x * rows[0].y) + (middle.y * rows[1].y) + (middle.z * rows[2].y)),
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
  at(kZ, kX) = ((kClipSpan * (frame.eye_x - tile.left) / width) - 1.0F) / distance;
  at(kZ, kY) = (1.0F - (kClipSpan * (frame.eye_y - tile.top) / height)) / distance;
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
