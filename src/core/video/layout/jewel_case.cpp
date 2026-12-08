#include "core/video/layout/jewel_case.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

#include "core/attributes.h"

namespace foc::video::layout {
namespace {

constexpr float kPi = std::numbers::pi_v<float>;
constexpr float kHalfPi = kPi / 2.0F;
constexpr float kTwoPi = kPi * 2.0F;
constexpr float kHalf = 0.5F;
constexpr float kQuarter = 0.25F;
constexpr float kPrintLift = 0.08F;  // the print, in front of the tray's front (no fighting over depth)
constexpr float kLeast = 0.01F;      // the least of a measure that may be 0 in the settings
constexpr float kSame = 0.001F;      // two places this near are one
constexpr std::uint32_t kMostSides = 64;
constexpr std::uint32_t kMostKnuckles = 32;

bool same(float one, float other) noexcept {
  return std::fabs(one - other) < kSame;
}

Vec3 minus(Vec3 one, Vec3 other) noexcept {
  return Vec3{.x = one.x - other.x, .y = one.y - other.y, .z = one.z - other.z};
}

Vec3 cross(Vec3 one, Vec3 other) noexcept {
  return Vec3{.x = (one.y * other.z) - (one.z * other.y),
              .y = (one.z * other.x) - (one.x * other.z),
              .z = (one.x * other.y) - (one.y * other.x)};
}

float dot(Vec3 one, Vec3 other) noexcept {
  return (one.x * other.x) + (one.y * other.y) + (one.z * other.z);
}

Vec3 unit(Vec3 vector) noexcept {
  const float length = std::sqrt(dot(vector, vector));
  return length > 0.0F ? Vec3{.x = vector.x / length, .y = vector.y / length, .z = vector.z / length}
                       : vector;
}

// The measures as built: each at least kLeast where it divides, and the corners no larger than
// the sides they round.
struct Measures {
  float width;
  float height;
  float thickness;
  float corner;
  float lid;
  float lip;
  float gap;
  float gap_depth;
  float back_corner;
  std::uint32_t steps;
  std::uint32_t sides;
};

Measures measures(const CaseShape& shape) noexcept {
  Measures made{};
  made.width = std::max(shape.width, 1.0F);
  made.height = std::max(shape.height, 1.0F);
  made.thickness = std::max(shape.thickness, 1.0F);
  made.corner = std::clamp(shape.corner, kLeast, std::min(made.width, made.height) * kHalf);
  // Front to back: the lid's plate, its lip, the gap, the tray's wall, the back's corner.
  made.back_corner = std::clamp(shape.back_corner, kLeast, made.thickness * kQuarter);
  made.lid = std::clamp(shape.lid, kLeast, made.thickness * kQuarter);
  made.lip = std::clamp(shape.lip, kLeast, made.thickness * kQuarter);
  made.gap = std::clamp(shape.gap, kLeast, made.thickness * kQuarter);
  made.gap_depth = std::clamp(shape.gap_depth, kLeast, made.width * kQuarter);
  made.steps = std::max(shape.corner_steps, 1U);
  made.sides = std::clamp(shape.knuckle_sides, 3U, kMostSides);
  return made;
}

// The cross-section's points (x, z) from the front of the spine round the back to the front of the
// opening side - the face from each point to the next, its normal and what it shows.
struct ProfilePoint {
  float x = 0.0F;
  float z = 0.0F;
  float normal_x = 0.0F;  // smooth points (on a rounded corner): the normal there
  float normal_z = 0.0F;
  bool smooth = false;
  CaseSurface next = CaseSurface::Plastic;  // the face to the next point
};

constexpr std::size_t kMostSteps = 32;
constexpr std::size_t kMostProfile = 8 + (2 * (kMostSteps + 1));

std::uint32_t profile_points(std::uint32_t steps) noexcept {
  return 6 + (2 * (steps + 1));
}

std::size_t profile(const Measures& sizes, std::span<ProfilePoint> out) noexcept {
  std::size_t count = 0;
  const auto flat = [&out, &count](float across, float depth, CaseSurface next) {
    out[count++] = ProfilePoint{.x = across, .z = depth, .next = next};
  };
  const float lip_end = sizes.lid + sizes.lip;
  const float wall = lip_end + sizes.gap;
  flat(0.0F, sizes.lid, CaseSurface::Plastic);       // the lid's lip
  flat(0.0F, lip_end, CaseSurface::Gap);             // into the gap...
  flat(sizes.gap_depth, lip_end, CaseSurface::Gap);  // ...its floor...
  flat(sizes.gap_depth, wall, CaseSurface::Gap);     // ...and out again
  flat(0.0F, wall, CaseSurface::Inlay);              // the tray's wall: the hinge side's spine
  const auto arc = [&out, &count, &sizes](float centre_x, float centre_z, float from, float to,
                                          CaseSurface after) {
    for (std::uint32_t step = 0; step <= sizes.steps; ++step) {
      const float angle = from + ((to - from) * static_cast<float>(step) / static_cast<float>(sizes.steps));
      const float along_x = std::cos(angle);
      const float along_z = std::sin(angle);
      out[count++] = ProfilePoint{.x = centre_x + (sizes.back_corner * along_x),
                                  .z = centre_z + (sizes.back_corner * along_z),
                                  .normal_x = along_x,
                                  .normal_z = along_z,
                                  .smooth = true,
                                  .next = step == sizes.steps ? after : CaseSurface::Plastic};
    }
  };
  const float back = sizes.thickness - sizes.back_corner;
  arc(sizes.back_corner, back, kPi, kHalfPi, CaseSurface::Inlay);                 // then the back
  arc(sizes.width - sizes.back_corner, back, kHalfPi, 0.0F, CaseSurface::Inlay);  // then the opening side
  flat(sizes.width, sizes.lid, CaseSurface::Plastic);  // (to the first point: the front, under the lid)
  return count;
}

class Builder {
 public:
  explicit Builder(CaseMesh& mesh FOC_LIFETIMEBOUND) noexcept : mesh_(&mesh) {}

  std::uint16_t vertex(Vec3 position, Vec3 normal, float texture_u, float texture_v, CaseSurface surface) {
    mesh_->vertices.push_back(CaseVertex{
        .position = position, .normal = unit(normal), .u = texture_u, .v = texture_v, .surface = surface});
    return static_cast<std::uint16_t>(mesh_->vertices.size() - 1);
  }

  // A triangle wound to face `outward`.
  void triangle(std::uint16_t first, std::uint16_t second, std::uint16_t third, Vec3 outward) {
    const Vec3 at = mesh_->vertices.at(first).position;
    const Vec3 facing =
        cross(minus(mesh_->vertices.at(second).position, at), minus(mesh_->vertices.at(third).position, at));
    if (dot(facing, outward) < 0.0F) {
      std::swap(second, third);
    }
    mesh_->indices.push_back(first);
    mesh_->indices.push_back(second);
    mesh_->indices.push_back(third);
  }

  // Four corners in order round a quadrilateral.
  void quad(std::array<std::uint16_t, 4> corners, Vec3 outward) {
    triangle(corners[0], corners[1], corners[2], outward);
    triangle(corners[0], corners[2], corners[3], outward);
  }

 private:
  CaseMesh* mesh_;
};

// The front outline: a rounded rectangle, clockwise on the screen from the top left corner's start,
// each point with its outward direction (in the x-y plane).
struct Outline {
  std::array<float, 4 * (kMostSteps + 1)> x{};
  std::array<float, 4 * (kMostSteps + 1)> y{};
  std::array<float, 4 * (kMostSteps + 1)> normal_x{};
  std::array<float, 4 * (kMostSteps + 1)> normal_y{};
  std::size_t count = 0;
};

void outline(const Measures& sizes, Outline& out) noexcept {
  const float radius = sizes.corner;
  const std::array<float, 4> centre_x{radius, sizes.width - radius, sizes.width - radius, radius};
  const std::array<float, 4> centre_y{radius, radius, sizes.height - radius, sizes.height - radius};
  out.count = 0;
  for (std::size_t corner = 0; corner < 4; ++corner) {
    const float start = kPi + (static_cast<float>(corner) * kHalfPi);  // the left, the top...
    for (std::uint32_t step = 0; step <= sizes.steps; ++step) {
      const float angle = start + (kHalfPi * static_cast<float>(step) / static_cast<float>(sizes.steps));
      const std::size_t at = out.count++;
      out.normal_x.at(at) = std::cos(angle);
      out.normal_y.at(at) = std::sin(angle);
      out.x.at(at) = centre_x.at(corner) + (radius * out.normal_x.at(at));
      out.y.at(at) = centre_y.at(corner) + (radius * out.normal_y.at(at));
    }
  }
}

// A flat face of the outline's shape at `z`, facing `facing_z` (-1: the front), as a fan.
void outline_face(Builder& build, const Measures& sizes, const Outline& ring, float depth, float facing_z,
                  CaseSurface surface, const InlayPanels& panels) {
  const Vec3 normal{.x = 0.0F, .y = 0.0F, .z = facing_z};
  const float back_share = panels.right_start - panels.left_end;
  const auto u_of = [&](float across) {
    return surface == CaseSurface::TrayFront ? panels.left_end + (back_share * across / sizes.width) : 0.0F;
  };
  const auto v_of = [&](float down) {
    return surface == CaseSurface::TrayFront ? down / sizes.height : 0.0F;
  };
  const std::uint16_t middle =
      build.vertex(Vec3{.x = sizes.width * kHalf, .y = sizes.height * kHalf, .z = depth}, normal,
                   u_of(sizes.width * kHalf), v_of(sizes.height * kHalf), surface);
  const std::uint16_t start = build.vertex(Vec3{.x = ring.x[0], .y = ring.y[0], .z = depth}, normal,
                                           u_of(ring.x[0]), v_of(ring.y[0]), surface);
  std::uint16_t previous = start;
  for (std::size_t at = 1; at < ring.count; ++at) {
    const std::uint16_t next = build.vertex(Vec3{.x = ring.x.at(at), .y = ring.y.at(at), .z = depth}, normal,
                                            u_of(ring.x.at(at)), v_of(ring.y.at(at)), surface);
    build.triangle(middle, previous, next, normal);
    previous = next;
  }
  build.triangle(middle, previous, start, normal);
}

// The lid's walls: the outline from z = 0 to the plate's back.
void lid_walls(Builder& build, const Measures& sizes, const Outline& ring) {
  std::uint16_t first_front = 0;
  std::uint16_t first_back = 0;
  std::uint16_t front = 0;
  std::uint16_t back = 0;
  for (std::size_t at = 0; at < ring.count; ++at) {
    const Vec3 normal{.x = ring.normal_x.at(at), .y = ring.normal_y.at(at), .z = 0.0F};
    const std::uint16_t new_front = build.vertex(Vec3{.x = ring.x.at(at), .y = ring.y.at(at), .z = 0.0F},
                                                 normal, 0.0F, 0.0F, CaseSurface::Lid);
    const std::uint16_t new_back = build.vertex(Vec3{.x = ring.x.at(at), .y = ring.y.at(at), .z = sizes.lid},
                                                normal, 0.0F, 0.0F, CaseSurface::Lid);
    if (at == 0) {
      first_front = new_front;
      first_back = new_back;
    } else {
      const std::size_t before = at - 1;
      const Vec3 outward{
          .x = ring.normal_x.at(before) + normal.x, .y = ring.normal_y.at(before) + normal.y, .z = 0.0F};
      build.quad({front, new_front, new_back, back}, outward);
    }
    front = new_front;
    back = new_back;
  }
  const Vec3 closing{.x = ring.normal_x.at(ring.count - 1) + ring.normal_x[0],
                     .y = ring.normal_y.at(ring.count - 1) + ring.normal_y[0],
                     .z = 0.0F};
  build.quad({front, first_front, first_back, back}, closing);
}

// The texture coordinates of a wall's point on the inlay: the hinge side's spine (its back at the
// panel's left), the back (read from behind), the opening side's spine (its front at the left).
struct WallMap {
  float u = 0.0F;
  float v = 0.0F;
};

WallMap wall_map(const Measures& sizes, const InlayPanels& panels, const ProfilePoint& from,
                 const ProfilePoint& to, bool at_to, float down) {
  const ProfilePoint& point = at_to ? to : from;
  const float along = down / sizes.height;
  const float wall_back = sizes.thickness - sizes.back_corner;
  if (same(from.x, 0.0F) && same(to.x, 0.0F)) {  // the hinge side's wall
    const float wall_front = sizes.lid + sizes.lip + sizes.gap;
    const float share = (wall_back - point.z) / std::max(wall_back - wall_front, kLeast);
    return WallMap{.u = panels.left_end * std::clamp(share, 0.0F, 1.0F), .v = along};
  }
  if (same(from.x, sizes.width) && same(to.x, sizes.width)) {  // the opening side's wall
    const float share = (point.z - sizes.lid) / std::max(wall_back - sizes.lid, kLeast);
    return WallMap{.u = panels.right_start + ((1.0F - panels.right_start) * std::clamp(share, 0.0F, 1.0F)),
                   .v = along};
  }
  // The back.
  const float share = (sizes.width - sizes.back_corner - point.x) /
                      std::max(sizes.width - sizes.back_corner - sizes.back_corner, kLeast);
  return WallMap{
      .u = panels.left_end + ((panels.right_start - panels.left_end) * std::clamp(share, 0.0F, 1.0F)),
      .v = along};
}

// The cross-section extruded down the case's height: its walls (not the front, under the lid).
void body_walls(Builder& build, const Measures& sizes, std::span<const ProfilePoint> points,
                const InlayPanels& panels) {
  for (std::size_t at = 0; at + 1 < points.size(); ++at) {
    const ProfilePoint& from = points[at];
    const ProfilePoint& to = points[at + 1];
    const Vec3 flat{.x = to.z - from.z, .y = 0.0F, .z = from.x - to.x};  // (the profile runs clockwise)
    const Vec3 face = unit(Vec3{.x = -flat.x, .y = 0.0F, .z = -flat.z});
    const auto normal_at = [&face](const ProfilePoint& point) {
      return point.smooth ? Vec3{.x = point.normal_x, .y = 0.0F, .z = point.normal_z} : face;
    };
    const bool smooth = from.smooth && to.smooth;
    const Vec3 from_normal = smooth ? normal_at(from) : face;
    const Vec3 to_normal = smooth ? normal_at(to) : face;
    const CaseSurface surface = from.next;
    const bool mapped = surface == CaseSurface::Inlay;
    std::array<std::uint16_t, 4> corners{};
    const std::array<float, 2> heights{0.0F, sizes.height};
    for (std::size_t end = 0; end < 2; ++end) {
      const float down = heights.at(end);
      const WallMap at_from = mapped ? wall_map(sizes, panels, from, to, false, down) : WallMap{};
      const WallMap at_to = mapped ? wall_map(sizes, panels, from, to, true, down) : WallMap{};
      corners.at(end == 0 ? 0 : 3) =
          build.vertex(Vec3{.x = from.x, .y = down, .z = from.z}, from_normal, at_from.u, at_from.v, surface);
      corners.at(end == 0 ? 1 : 2) =
          build.vertex(Vec3{.x = to.x, .y = down, .z = to.z}, to_normal, at_to.u, at_to.v, surface);
    }
    build.quad(corners, Vec3{.x = from_normal.x + to_normal.x, .y = 0.0F, .z = from_normal.z + to_normal.z});
  }
}

// The cross-section as a flat face at the top (y = 0) or the bottom, ribbed in the shader: cut into
// triangles by its ears (it is not convex: the gap).
void body_cap(Builder& build, std::span<const ProfilePoint> points, float level, float facing_y) {
  const Vec3 normal{.x = 0.0F, .y = facing_y, .z = 0.0F};
  std::array<std::uint16_t, kMostProfile> made{};
  std::array<std::size_t, kMostProfile> left{};
  const std::size_t count = points.size();
  for (std::size_t at = 0; at < count; ++at) {
    made.at(at) = build.vertex(Vec3{.x = points[at].x, .y = level, .z = points[at].z}, normal, 0.0F, 0.0F,
                               CaseSurface::Ribbed);
    left.at(at) = at;
  }
  // Which way round the profile runs (its area's sign, x across and z down).
  float area = 0.0F;
  for (std::size_t at = 0; at < count; ++at) {
    const ProfilePoint& one = points[at];
    const ProfilePoint& other = points[(at + 1) % count];
    area += (one.x * other.z) - (other.x * one.z);
  }
  const float turn = area < 0.0F ? -1.0F : 1.0F;
  const auto corner_turn = [&points, &left](std::size_t before, std::size_t at, std::size_t after) {
    const ProfilePoint& one = points[left.at(before)];
    const ProfilePoint& two = points[left.at(at)];
    const ProfilePoint& three = points[left.at(after)];
    return ((two.x - one.x) * (three.z - one.z)) - ((two.z - one.z) * (three.x - one.x));
  };
  const auto inside = [&points, &left](std::size_t before, std::size_t at, std::size_t after,
                                       std::size_t other) {
    const ProfilePoint& one = points[left.at(before)];
    const ProfilePoint& two = points[left.at(at)];
    const ProfilePoint& three = points[left.at(after)];
    const ProfilePoint& point = points[left.at(other)];
    const auto side = [](const ProfilePoint& from, const ProfilePoint& to, const ProfilePoint& at_point) {
      return ((to.x - from.x) * (at_point.z - from.z)) - ((to.z - from.z) * (at_point.x - from.x));
    };
    const float ab = side(one, two, point);
    const float bc = side(two, three, point);
    const float ca = side(three, one, point);
    return (ab > 0.0F && bc > 0.0F && ca > 0.0F) || (ab < 0.0F && bc < 0.0F && ca < 0.0F);
  };
  std::size_t remaining = count;
  while (remaining > 3) {
    std::size_t ear = remaining;
    for (std::size_t at = 0; at < remaining && ear == remaining; ++at) {
      const std::size_t before = (at + remaining - 1) % remaining;
      const std::size_t after = (at + 1) % remaining;
      if (corner_turn(before, at, after) * turn <= 0.0F) {
        continue;  // a reflex corner (or none)
      }
      bool empty = true;
      for (std::size_t other = 0; other < remaining && empty; ++other) {
        empty = other == before || other == at || other == after || !inside(before, at, after, other);
      }
      if (empty) {
        ear = at;
      }
    }
    if (ear == remaining) {
      ear = 0;  // (a degenerate profile: any corner, so that it ends)
    }
    const std::size_t before = (ear + remaining - 1) % remaining;
    const std::size_t after = (ear + 1) % remaining;
    build.triangle(made.at(left.at(before)), made.at(left.at(ear)), made.at(left.at(after)), normal);
    for (std::size_t at = ear; at + 1 < remaining; ++at) {
      left.at(at) = left.at(at + 1);
    }
    --remaining;
  }
  build.triangle(made.at(left[0]), made.at(left[1]), made.at(left[2]), normal);
}

// The hinge's knuckles: short cylinders along the spine, in the gap between the lid and the tray.
std::uint32_t knuckle_count(const CaseShape& shape, const Measures& sizes) noexcept;

// A knuckle's axis (along y) and its round.
struct Knuckle {
  float axis_x = 0.0F;
  float axis_z = 0.0F;
  float radius = 0.0F;
  std::uint32_t sides = 0;
};

// A knuckle's side: two rings shared round (smooth), from `top` to `bottom`.
void knuckle_side(Builder& build, const Knuckle& knuckle, float top, float bottom) {
  const std::array<float, 2> ends{top, bottom};
  std::uint16_t first = 0;
  for (std::uint32_t side = 0; side < knuckle.sides; ++side) {
    const float angle = kTwoPi * static_cast<float>(side) / static_cast<float>(knuckle.sides);
    const Vec3 normal{.x = std::cos(angle), .y = 0.0F, .z = std::sin(angle)};
    for (std::size_t end = 0; end < ends.size(); ++end) {
      const std::uint16_t made = build.vertex(Vec3{.x = knuckle.axis_x + (knuckle.radius * normal.x),
                                                   .y = ends.at(end),
                                                   .z = knuckle.axis_z + (knuckle.radius * normal.z)},
                                              normal, 0.0F, 0.0F, CaseSurface::Plastic);
      if (side == 0 && end == 0) {
        first = made;
      }
    }
  }
  const auto top_of = [first](std::uint32_t at) { return static_cast<std::uint16_t>(first + (2 * at)); };
  for (std::uint32_t side = 0; side < knuckle.sides; ++side) {
    const std::uint32_t next = (side + 1) % knuckle.sides;
    const float angle = kTwoPi * (static_cast<float>(side) + kHalf) / static_cast<float>(knuckle.sides);
    build.quad({top_of(side), top_of(next), static_cast<std::uint16_t>(top_of(next) + 1),
                static_cast<std::uint16_t>(top_of(side) + 1)},
               Vec3{.x = std::cos(angle), .y = 0.0F, .z = std::sin(angle)});
  }
}

// A knuckle's end: a flat disc at `level`, facing up (-1) or down.
void knuckle_end(Builder& build, const Knuckle& knuckle, float level, float facing_y) {
  const Vec3 normal{.x = 0.0F, .y = facing_y, .z = 0.0F};
  std::uint16_t cap = 0;
  for (std::uint32_t side = 0; side < knuckle.sides; ++side) {
    const float angle = kTwoPi * static_cast<float>(side) / static_cast<float>(knuckle.sides);
    const std::uint16_t made = build.vertex(Vec3{.x = knuckle.axis_x + (knuckle.radius * std::cos(angle)),
                                                 .y = level,
                                                 .z = knuckle.axis_z + (knuckle.radius * std::sin(angle))},
                                            normal, 0.0F, 0.0F, CaseSurface::Plastic);
    if (side == 0) {
      cap = made;
    }
  }
  for (std::uint32_t side = 1; side + 1 < knuckle.sides; ++side) {
    build.triangle(cap, static_cast<std::uint16_t>(cap + side), static_cast<std::uint16_t>(cap + side + 1),
                   normal);
  }
}

void knuckles(Builder& build, const CaseShape& shape, const Measures& sizes) {
  const std::uint32_t count = knuckle_count(shape, sizes);
  const float gap = std::max(shape.knuckle_gap, 0.0F);
  const float length =
      count == 0 ? 0.0F : (sizes.height - (static_cast<float>(count + 1) * gap)) / static_cast<float>(count);
  if (length <= 0.0F) {
    return;
  }
  const float radius = std::clamp(shape.knuckle_radius, kLeast, sizes.lip + sizes.gap);
  const Knuckle knuckle{.axis_x = radius,  // (touching the spine's plane: within the case's bounds)
                        .axis_z = sizes.lid + sizes.lip + (sizes.gap * kHalf),
                        .radius = radius,
                        .sides = sizes.sides};
  for (std::uint32_t at = 0; at < count; ++at) {
    const float top = gap + (static_cast<float>(at) * (length + gap));
    knuckle_side(build, knuckle, top, top + length);
    knuckle_end(build, knuckle, top, -1.0F);
    knuckle_end(build, knuckle, top + length, 1.0F);
  }
}

std::uint32_t knuckle_count(const CaseShape& shape, const Measures& sizes) noexcept {
  const float gap = std::max(shape.knuckle_gap, 0.0F);
  const std::uint32_t wanted = std::min(shape.knuckles, kMostKnuckles);
  const bool room = wanted != 0 && sizes.height - (static_cast<float>(wanted + 1) * gap) > 0.0F;
  return room ? wanted : 0;
}

}  // namespace

float hinge_wall(const CaseShape& shape) noexcept {
  const Measures sizes = measures(shape);
  return sizes.thickness - sizes.back_corner - (sizes.lid + sizes.lip + sizes.gap);
}

float opening_wall(const CaseShape& shape) noexcept {
  const Measures sizes = measures(shape);
  return sizes.thickness - sizes.back_corner - sizes.lid;
}

Vec3 print_corner(const CaseShape& shape) noexcept {
  const Measures sizes = measures(shape);
  const float print = std::clamp(shape.print, 1.0F, std::min(sizes.width, sizes.height));
  const float right = std::clamp(sizes.width - shape.print_edge, print, sizes.width);
  return Vec3{.x = right - print,
              .y = (sizes.height - print) * kHalf,
              .z = sizes.lid - std::min(kPrintLift, sizes.lid * kHalf)};
}

InlayPanels inlay_panels(const CaseShape& shape) noexcept {
  const Measures sizes = measures(shape);
  const float hinge = std::max(hinge_wall(shape), kLeast);
  const float opening = std::max(opening_wall(shape), kLeast);
  const float whole = hinge + sizes.width + opening;
  return InlayPanels{.left_end = hinge / whole, .right_start = (hinge + sizes.width) / whole};
}

CaseCounts case_counts(const CaseShape& shape) noexcept {
  const Measures sizes = measures(shape);
  const std::uint32_t steps = std::min<std::uint32_t>(sizes.steps, kMostSteps);
  const std::uint32_t ring = 4 * (steps + 1);
  const std::uint32_t points = profile_points(steps);
  const std::uint32_t sides = sizes.sides;
  const std::uint32_t knuckles = knuckle_count(shape, sizes);
  const std::uint32_t vertices =
      (1 + ring) + (2 * ring) + (1 + ring) + 4 + (4 * (points - 1)) + (2 * points) + (knuckles * 4 * sides);
  const std::uint32_t triangles = ring + (2 * ring) + ring + 2 + (2 * (points - 1)) + (2 * (points - 2)) +
                                  (knuckles * ((2 * sides) + (2 * (sides - 2))));
  return CaseCounts{.vertices = vertices, .indices = 3 * triangles};
}

void build_case(const CaseShape& shape, CaseMesh& out) {
  Measures sizes = measures(shape);
  sizes.steps = std::min<std::uint32_t>(sizes.steps, kMostSteps);
  const CaseCounts counts = case_counts(shape);
  out.vertices.clear();
  out.indices.clear();
  out.vertices.reserve(counts.vertices);
  out.indices.reserve(counts.indices);
  const InlayPanels panels = inlay_panels(shape);
  Builder build(out);
  Outline ring;
  outline(sizes, ring);

  // What is seen through the lid: the tray's front, the print on it.
  outline_face(build, sizes, ring, sizes.lid, -1.0F, CaseSurface::TrayFront, panels);
  const float print = std::clamp(shape.print, 1.0F, std::min(sizes.width, sizes.height));
  const Vec3 corner = print_corner(shape);
  const Vec3 facing{.x = 0.0F, .y = 0.0F, .z = -1.0F};
  build.quad({build.vertex(corner, facing, 0.0F, 0.0F, CaseSurface::Print),
              build.vertex(Vec3{.x = corner.x + print, .y = corner.y, .z = corner.z}, facing, 1.0F, 0.0F,
                           CaseSurface::Print),
              build.vertex(Vec3{.x = corner.x + print, .y = corner.y + print, .z = corner.z}, facing, 1.0F,
                           1.0F, CaseSurface::Print),
              build.vertex(Vec3{.x = corner.x, .y = corner.y + print, .z = corner.z}, facing, 0.0F, 1.0F,
                           CaseSurface::Print)},
             facing);

  // The body behind the lid: the spine's cross-section down the case's height.
  std::array<ProfilePoint, kMostProfile> points{};
  const std::size_t count = profile(sizes, points);
  const std::span<const ProfilePoint> cut(points.data(), count);
  body_walls(build, sizes, cut, panels);
  body_cap(build, cut, 0.0F, -1.0F);
  body_cap(build, cut, sizes.height, 1.0F);
  knuckles(build, shape, sizes);

  // Last, the clear lid.
  out.lid_first = static_cast<std::uint32_t>(out.indices.size());
  outline_face(build, sizes, ring, 0.0F, -1.0F, CaseSurface::Lid, panels);
  lid_walls(build, sizes, ring);
}

}  // namespace foc::video::layout
