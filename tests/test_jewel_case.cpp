// Layout C's jewel case (core/video/layout/jewel_case.h): the mesh made from the measures - its
// counts as case_counts says, unit normals wound outward, bounds equal to the measures, the
// thickness and the hinge's knuckles as asked, the caps' triangles covering the cross-section
// exactly once - and the inlay's panels it maps.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

#include "core/video/layout/jewel_case.h"
#include "testing.h"

namespace {

using foc::video::layout::build_case;
using foc::video::layout::case_counts;
using foc::video::layout::CaseCounts;
using foc::video::layout::CaseMesh;
using foc::video::layout::CaseShape;
using foc::video::layout::CaseSurface;
using foc::video::layout::CaseVertex;
using foc::video::layout::inlay_panels;
using foc::video::layout::InlayPanels;
using foc::video::layout::Vec3;

constexpr float kNear = 0.001F;

Vec3 minus(Vec3 one, Vec3 other) {
  return Vec3{.x = one.x - other.x, .y = one.y - other.y, .z = one.z - other.z};
}

Vec3 cross(Vec3 one, Vec3 other) {
  return Vec3{.x = (one.y * other.z) - (one.z * other.y),
              .y = (one.z * other.x) - (one.x * other.z),
              .z = (one.x * other.y) - (one.y * other.x)};
}

float dot(Vec3 one, Vec3 other) {
  return (one.x * other.x) + (one.y * other.y) + (one.z * other.z);
}

struct Bounds {
  Vec3 least{.x = 1e9F, .y = 1e9F, .z = 1e9F};
  Vec3 most{.x = -1e9F, .y = -1e9F, .z = -1e9F};
};

Bounds bounds_of(const CaseMesh& mesh) {
  Bounds made;
  for (const CaseVertex& vertex : mesh.vertices) {
    made.least.x = std::min(made.least.x, vertex.position.x);
    made.least.y = std::min(made.least.y, vertex.position.y);
    made.least.z = std::min(made.least.z, vertex.position.z);
    made.most.x = std::max(made.most.x, vertex.position.x);
    made.most.y = std::max(made.most.y, vertex.position.y);
    made.most.z = std::max(made.most.z, vertex.position.z);
  }
  return made;
}

// Every triangle wound to face the way its vertices' normals point (outward).
bool wound_outward(const CaseMesh& mesh) {
  for (std::size_t at = 0; at + 2 < mesh.indices.size(); at += 3) {
    const CaseVertex& one = mesh.vertices.at(mesh.indices.at(at));
    const CaseVertex& two = mesh.vertices.at(mesh.indices.at(at + 1));
    const CaseVertex& three = mesh.vertices.at(mesh.indices.at(at + 2));
    const Vec3 facing = cross(minus(two.position, one.position), minus(three.position, one.position));
    const Vec3 normals{.x = one.normal.x + two.normal.x + three.normal.x,
                       .y = one.normal.y + two.normal.y + three.normal.y,
                       .z = one.normal.z + two.normal.z + three.normal.z};
    if (dot(facing, normals) < 0.0F) {
      return false;
    }
  }
  return true;
}

// The area of the triangles of one surface lying in the plane y = `plane`.
float cap_area(const CaseMesh& mesh, float plane) {
  float area = 0.0F;
  for (std::size_t at = 0; at + 2 < mesh.indices.size(); at += 3) {
    const CaseVertex& one = mesh.vertices.at(mesh.indices.at(at));
    const CaseVertex& two = mesh.vertices.at(mesh.indices.at(at + 1));
    const CaseVertex& three = mesh.vertices.at(mesh.indices.at(at + 2));
    if (one.surface != CaseSurface::Ribbed || std::fabs(one.position.y - plane) > kNear) {
      continue;
    }
    const Vec3 facing = cross(minus(two.position, one.position), minus(three.position, one.position));
    area += std::sqrt(dot(facing, facing)) / 2.0F;
  }
  return area;
}

std::size_t count_of(const CaseMesh& mesh, CaseSurface surface) {
  return static_cast<std::size_t>(std::ranges::count_if(
      mesh.vertices, [surface](const CaseVertex& vertex) { return vertex.surface == surface; }));
}

FOC_TEST(jewel_case_counts_are_as_said) {
  for (const std::uint32_t steps : {1U, 4U, 8U}) {
    for (const std::uint32_t knuckles : {0U, 1U, 4U, 7U}) {
      CaseShape shape;
      shape.corner_steps = steps;
      shape.knuckles = knuckles;
      CaseMesh mesh;
      build_case(shape, mesh);
      const CaseCounts counts = case_counts(shape);
      FOC_CHECK(mesh.vertices.size() == counts.vertices);
      FOC_CHECK(mesh.indices.size() == counts.indices);
      FOC_CHECK(mesh.indices.size() % 3 == 0);
      FOC_CHECK(mesh.lid_first > 0 && mesh.lid_first < mesh.indices.size() && mesh.lid_first % 3 == 0);
      FOC_CHECK(std::ranges::all_of(mesh.indices,
                                    [&mesh](std::uint16_t index) { return index < mesh.vertices.size(); }));
    }
  }
  // The default: a few hundred triangles.
  const CaseCounts standard = case_counts(CaseShape{});
  FOC_CHECK(standard.indices / 3 >= 200 && standard.indices / 3 <= 400);
}

FOC_TEST(jewel_case_normals_are_unit_and_outward) {
  CaseMesh mesh;
  build_case(CaseShape{}, mesh);
  FOC_CHECK(std::ranges::all_of(mesh.vertices, [](const CaseVertex& vertex) {
    return std::fabs(std::sqrt(dot(vertex.normal, vertex.normal)) - 1.0F) < kNear;
  }));
  FOC_CHECK(wound_outward(mesh));
  // The lid's triangles come last, and only they.
  for (std::size_t at = 0; at < mesh.indices.size(); ++at) {
    const bool lid = mesh.vertices.at(mesh.indices.at(at)).surface == CaseSurface::Lid;
    FOC_CHECK(lid == (at >= mesh.lid_first));
  }
}

FOC_TEST(jewel_case_bounds_are_its_measures) {
  for (const float thickness : {4.4F, 10.4F, 24.0F}) {
    CaseShape shape;
    shape.thickness = thickness;
    CaseMesh mesh;
    build_case(shape, mesh);
    const Bounds bounds = bounds_of(mesh);
    FOC_CHECK(std::fabs(bounds.least.x) < kNear && std::fabs(bounds.least.y) < kNear &&
              std::fabs(bounds.least.z) < kNear);
    FOC_CHECK(std::fabs(bounds.most.x - shape.width) < kNear &&
              std::fabs(bounds.most.y - shape.height) < kNear &&
              std::fabs(bounds.most.z - thickness) < kNear);
  }
}

FOC_TEST(jewel_case_print_lies_under_the_lid) {
  const CaseShape shape;
  CaseMesh mesh;
  build_case(shape, mesh);
  FOC_CHECK(count_of(mesh, CaseSurface::Print) == 4);
  for (const CaseVertex& vertex : mesh.vertices) {
    if (vertex.surface == CaseSurface::Print) {
      FOC_CHECK(vertex.position.z > 0.0F && vertex.position.z < shape.lid);
      FOC_CHECK(vertex.position.x >= shape.width - shape.print_edge - shape.print - kNear &&
                vertex.position.x <= shape.width - shape.print_edge + kNear);
      FOC_CHECK(vertex.normal.z < 0.0F);  // facing the front
    }
  }
}

FOC_TEST(jewel_case_hinge_knuckles_repeat_along_the_spine) {
  for (const std::uint32_t knuckles : {1U, 3U, 5U}) {
    CaseShape shape;
    shape.knuckles = knuckles;
    CaseMesh mesh;
    build_case(shape, mesh);
    // The knuckles' end discs: the plastic's faces whose normal is up or down, near the spine.
    std::size_t ends = 0;
    float first_top = 1e9F;
    for (const CaseVertex& vertex : mesh.vertices) {
      if (vertex.surface == CaseSurface::Plastic && std::fabs(vertex.normal.y) > 1.0F - kNear) {
        ++ends;
        first_top = std::min(first_top, vertex.position.y);
        FOC_CHECK(vertex.position.x >= -kNear && vertex.position.x <= (2.0F * shape.knuckle_radius) + kNear);
      }
    }
    FOC_CHECK(ends == std::size_t{2} * knuckles * shape.knuckle_sides);
    FOC_CHECK(std::fabs(first_top - shape.knuckle_gap) < kNear);
  }
  // No room for them: none.
  CaseShape crowded;
  crowded.knuckles = 30;
  crowded.knuckle_gap = 5.0F;
  FOC_CHECK(case_counts(crowded).vertices == case_counts(CaseShape{.knuckles = 0}).vertices);
}

FOC_TEST(jewel_case_caps_cover_the_cross_section_once) {
  for (const float thickness : {9.0F, 10.4F, 20.0F}) {  // (thinner: the lip and gap are made smaller)
    CaseShape shape;
    shape.thickness = thickness;
    CaseMesh mesh;
    build_case(shape, mesh);
    // The cross-section: the box behind the lid, less the gap's notch and the back's two rounded
    // corners - each a square less its quarter circle, the circle as the mesh has it (a fan of
    // straight segments).
    constexpr float kQuarter = std::numbers::pi_v<float> / 2.0F;
    const auto steps = static_cast<float>(shape.corner_steps);
    const float fan = steps / 2.0F * std::sin(kQuarter / steps);
    const float behind = (thickness - shape.lid) * shape.width;
    const float notch = shape.gap * shape.gap_depth;
    const float corner = shape.back_corner * shape.back_corner * (1.0F - fan);
    const float expected = behind - notch - (2.0F * corner);
    const float top = cap_area(mesh, 0.0F);
    const float bottom = cap_area(mesh, shape.height);
    FOC_CHECK(std::fabs(top - expected) < 0.01F && std::fabs(bottom - expected) < 0.01F);
  }
}

FOC_TEST(jewel_case_inlay_panels_follow_the_walls) {
  for (const float thickness : {6.0F, 10.4F, 20.0F}) {
    CaseShape shape;
    shape.thickness = thickness;
    const InlayPanels panels = inlay_panels(shape);
    FOC_CHECK(panels.left_end > 0.0F && panels.left_end < panels.right_start && panels.right_start < 1.0F);
    // The back's share is the case's width over the three walls' sum.
    const float whole =
        foc::video::layout::hinge_wall(shape) + shape.width + foc::video::layout::opening_wall(shape);
    FOC_CHECK(std::fabs((panels.right_start - panels.left_end) - (shape.width / whole)) < kNear);
    // Thicker cases: wider spines.
    CaseMesh mesh;
    build_case(shape, mesh);
    for (const CaseVertex& vertex : mesh.vertices) {
      if (vertex.surface == CaseSurface::Inlay || vertex.surface == CaseSurface::TrayFront) {
        FOC_CHECK(vertex.u >= -kNear && vertex.u <= 1.0F + kNear && vertex.v >= -kNear &&
                  vertex.v <= 1.0F + kNear);
      }
      // The hinge side's wall shows the left panel, the opening side's the right, the back between.
      if (vertex.surface == CaseSurface::Inlay && vertex.normal.x < -1.0F + kNear) {
        FOC_CHECK(vertex.u <= panels.left_end + kNear);
      }
      if (vertex.surface == CaseSurface::Inlay && vertex.normal.x > 1.0F - kNear) {
        FOC_CHECK(vertex.u >= panels.right_start - kNear);
      }
      if (vertex.surface == CaseSurface::Inlay && vertex.normal.z > 1.0F - kNear) {
        FOC_CHECK(vertex.u >= panels.left_end - kNear && vertex.u <= panels.right_start + kNear);
      }
    }
  }
  CaseShape thin;
  thin.thickness = 6.0F;
  CaseShape thick;
  thick.thickness = 20.0F;
  FOC_CHECK(inlay_panels(thick).left_end > inlay_panels(thin).left_end);
}

}  // namespace
