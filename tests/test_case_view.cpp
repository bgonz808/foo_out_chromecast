// Layout C's jewel cases seen and lit (core/video/layout/case_view.h, case_motion.h, case_light.h,
// inlay.h, scrim_shape.h): the print on the slot's square when unturned; the shader's matrix
// agreeing with the projection; every pose within the reach inside the tile; the shadow carried
// along the light onto the wall, and where it can fall; the motion bounded by the setting; the ribs' normal
// (the shader's twin); the inlay's panels and text; the text's one scrim outlined with its corners rounded
// both ways.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/case_light.h"
#include "core/video/layout/case_motion.h"
#include "core/video/layout/case_view.h"
#include "core/video/layout/inlay.h"
#include "core/video/layout/jewel_case.h"
#include "core/video/layout/scrim_shape.h"
#include "testing.h"

namespace {

using foc::video::layout::band_geometry;
using foc::video::layout::BandGeometry;
using foc::video::layout::BandShape;
using foc::video::layout::Box;
using foc::video::layout::box_occlusion;
using foc::video::layout::box_silhouette;
using foc::video::layout::BoxSilhouette;
using foc::video::layout::broad_occlusion;
using foc::video::layout::case_bounds;
using foc::video::layout::case_frame;
using foc::video::layout::case_matrices;
using foc::video::layout::case_outline;
using foc::video::layout::case_pose;
using foc::video::layout::case_shadow;
using foc::video::layout::case_shadow_tile;
using foc::video::layout::case_tile;
using foc::video::layout::CaseEye;
using foc::video::layout::CaseFrame;
using foc::video::layout::CaseMatrices;
using foc::video::layout::CaseOutline;
using foc::video::layout::CasePose;
using foc::video::layout::CaseShadow;
using foc::video::layout::CaseShape;
using foc::video::layout::inset_outline;
using foc::video::layout::kFacingCamera;
using foc::video::layout::kRadiansPerDegree;
using foc::video::layout::kTowardLight;
using foc::video::layout::kWallLight;
using foc::video::layout::light_past;
using foc::video::layout::Liveliness;
using foc::video::layout::motion_reach;
using foc::video::layout::neighbor_box;
using foc::video::layout::occlusion_reach;
using foc::video::layout::picture_eye;
using foc::video::layout::print_corner;
using foc::video::layout::project;
using foc::video::layout::rest_pose;
using foc::video::layout::Seen;
using foc::video::layout::seen_share;
using foc::video::layout::standing_frame;
using foc::video::layout::Vec3;
using foc::video::layout::visual_lights;
using foc::video::layout::VisualLight;
using foc::video::layout::wall_occlusion;
using foc::video::layout::WallLight;

constexpr float kNear = 0.05F;  // pixels

bool near(float one, float other, float tolerance = kNear) {
  return std::fabs(one - other) < tolerance;
}

bool same(float one, float other) {
  return std::fabs(one - other) < 1e-6F;
}

// A point through the shader's matrix: target pixels.
Seen through(const CaseMatrices& matrices, const Box& tile, Vec3 point) {
  std::array<float, 4> clip{};
  const std::array<float, 4> in{point.x, point.y, point.z, 1.0F};
  for (std::size_t column = 0; column < 4; ++column) {
    for (std::size_t row = 0; row < 4; ++row) {
      clip.at(column) += in.at(row) * matrices.to_clip.at((row * 4) + column);
    }
  }
  const float across = clip[0] / clip[3];
  const float down = clip[1] / clip[3];
  return Seen{.x = tile.left + ((across + 1.0F) / 2.0F * tile.width()),
              .y = tile.top + ((1.0F - down) / 2.0F * tile.height()),
              .depth = clip[2] / clip[3]};
}

FOC_TEST(case_fits_its_slot_unturned) {
  const CaseShape shape;
  const Box slot{.left = 470.0F, .top = 746.0F, .right = 770.0F, .bottom = 1046.0F};
  const CaseFrame frame = case_frame(shape, slot);
  // The case's middle plane: as wide as the slot, centred in it; its front a little larger (nearer).
  const Seen left = project(shape, frame, CasePose{}, Vec3{.x = 0.0F, .y = 62.5F, .z = 5.2F});
  const Seen right = project(shape, frame, CasePose{}, Vec3{.x = 142.0F, .y = 62.5F, .z = 5.2F});
  FOC_CHECK(near(left.x, slot.left) && near(right.x, slot.right) && near(left.y, 896.0F));
  const Box bounds = case_bounds(shape, frame, CasePose{});
  FOC_CHECK(bounds.left < slot.left && bounds.left > slot.left - 2.0F && bounds.right > slot.right &&
            bounds.right < slot.right + 2.0F);
  FOC_CHECK(bounds.top > slot.top && bounds.bottom < slot.bottom);  // (125 of 142 tall)
  // The print: in the case, toward the opening side.
  const Vec3 corner = print_corner(shape);
  const Seen print_left = project(shape, frame, CasePose{}, corner);
  FOC_CHECK(print_left.x > slot.left + 30.0F && print_left.y > slot.top);
}

FOC_TEST(case_matrix_agrees_with_the_projection) {
  const CaseShape shape;
  const Box slot{.left = 233.0F, .top = 739.0F, .right = 383.0F, .bottom = 889.0F};
  const CaseFrame frame = case_frame(shape, slot);
  const CasePose rest = rest_pose(18.0F * kRadiansPerDegree, false);
  const Box tile = case_tile(shape, frame, rest, motion_reach(Liveliness::Lively));
  const CasePose pose{.turn = 0.3F, .tip = -0.05F, .roll = 0.02F};
  const CaseMatrices matrices = case_matrices(shape, frame, pose, tile);
  for (const Vec3 point :
       {Vec3{}, Vec3{.x = 142.0F, .y = 125.0F, .z = 10.4F}, Vec3{.x = 20.0F, .y = 60.0F, .z = 3.0F},
        Vec3{.x = 0.0F, .y = 125.0F, .z = 0.0F}}) {
    const Seen expected = project(shape, frame, pose, point);
    const Seen seen = through(matrices, tile, point);
    FOC_CHECK(near(seen.x, expected.x, 0.01F) && near(seen.y, expected.y, 0.01F));
    FOC_CHECK(seen.depth > 0.0F && seen.depth < 1.0F);  // inside the depth range
  }
  // Nearer is less deep.
  const CasePose straight{};
  const CaseMatrices unturned = case_matrices(shape, frame, straight, tile);
  FOC_CHECK(through(unturned, tile, Vec3{.z = 0.0F}).depth < through(unturned, tile, Vec3{.z = 10.4F}).depth);
}

FOC_TEST(case_seen_from_one_eye) {
  const CaseShape shape;
  const Box slot{.left = 470.0F, .top = 746.0F, .right = 770.0F, .bottom = 1046.0F};
  const CaseFrame own = case_frame(shape, slot);
  const Vec3 middle{.x = shape.width / 2.0F, .y = shape.height / 2.0F, .z = shape.thickness / 2.0F};
  const CasePose pose{.turn = 0.4F, .tip = -0.1F, .roll = 0.03F};
  // An eye at the case's own camera: seen just as from it.
  const CaseFrame same_place = case_frame(
      shape, slot, CaseEye{.x = own.centre_x, .y = own.centre_y, .distance = own.distance * own.scale});
  for (const Vec3 point : {Vec3{}, Vec3{.x = 142.0F, .y = 125.0F, .z = 10.4F}, middle}) {
    const Seen one = project(shape, own, pose, point);
    const Seen other = project(shape, same_place, pose, point);
    FOC_CHECK(near(one.x, other.x, 1e-3F) && near(one.y, other.y, 1e-3F) &&
              near(one.depth, other.depth, 1e-3F));
  }
  // An eye far to the left and above: the middle's plane where it was; the case's front, nearer,
  // farther from the eye (right and down); its back, farther away, toward it.
  const CaseEye eye{.x = slot.left - 600.0F, .y = slot.top - 200.0F, .distance = 1350.0F};
  const CaseFrame frame = case_frame(shape, slot, eye);
  const Seen centre = project(shape, frame, CasePose{}, middle);
  FOC_CHECK(near(centre.x, frame.centre_x, 1e-3F) && near(centre.y, frame.centre_y, 1e-3F));
  const Vec3 front{.x = middle.x, .y = middle.y, .z = 0.0F};
  const Vec3 back{.x = middle.x, .y = middle.y, .z = shape.thickness};
  const Seen nearer = project(shape, frame, CasePose{}, front);
  const Seen farther = project(shape, frame, CasePose{}, back);
  FOC_CHECK(nearer.x > centre.x && nearer.y > centre.y && farther.x < centre.x && farther.y < centre.y);
  // Along the line from the eye's point through the middle.
  const float slope = (frame.centre_y - eye.y) / (frame.centre_x - eye.x);
  FOC_CHECK(near((nearer.y - centre.y) / (nearer.x - centre.x), slope, 1e-3F));
  // The shader's matrix agrees with it.
  const CasePose rest = rest_pose(18.0F * kRadiansPerDegree, false);
  const Box tile = case_tile(shape, frame, rest, motion_reach(Liveliness::Lively));
  const CaseMatrices matrices = case_matrices(shape, frame, pose, tile);
  for (const Vec3 point : {Vec3{}, Vec3{.x = 142.0F, .y = 125.0F, .z = 10.4F}, middle}) {
    const Seen expected = project(shape, frame, pose, point);
    const Seen seen = through(matrices, tile, point);
    FOC_CHECK(near(seen.x, expected.x, 0.01F) && near(seen.y, expected.y, 0.01F));
    FOC_CHECK(seen.depth > 0.0F && seen.depth < 1.0F);
  }
  // The wall's pixels a millimetre and its point behind the middle: a point on the wall as seen.
  const CaseShadow shadow = case_shadow(shape, frame, CasePose{}, kWallLight);
  const Vec3 on_wall{.x = middle.x + 30.0F, .y = middle.y - 20.0F, .z = middle.z + shadow.wall};
  const Seen wall_seen = project(shape, frame, CasePose{}, on_wall);
  FOC_CHECK(near(shadow.wall_x + (30.0F * shadow.pixels_a_millimetre), wall_seen.x, 1e-2F) &&
            near(shadow.wall_y - (20.0F * shadow.pixels_a_millimetre), wall_seen.y, 1e-2F));
  // Its footprint: the corners seen straight back on the wall, about that point.
  FOC_CHECK(near((shadow.footprint.left + shadow.footprint.right) / 2.0F, shadow.wall_x, 1e-2F) &&
            near((shadow.footprint.top + shadow.footprint.bottom) / 2.0F, shadow.wall_y, 1e-2F));
  // A neighbor in this case's view: its middle seen where its own frame puts it.
  const Box beside{
      .left = slot.right + 40.0F, .top = slot.top, .right = slot.right + 340.0F, .bottom = slot.bottom};
  const CaseFrame next = case_frame(shape, beside, eye);
  const CaseShadow other = case_shadow(shape, next, CasePose{}, kWallLight);
  const std::array<Vec3, 8> box = neighbor_box(shadow, other, frame.distance);
  Vec3 sum{};
  for (const Vec3& corner : box) {
    sum = Vec3{.x = sum.x + corner.x, .y = sum.y + corner.y, .z = sum.z + corner.z};
  }
  const Vec3 mid{.x = sum.x / 8.0F, .y = sum.y / 8.0F, .z = sum.z / 8.0F};
  FOC_CHECK(near(eye.x + (frame.scale * mid.x * frame.distance / mid.z), next.centre_x, 1e-2F) &&
            near(eye.y + (frame.scale * mid.y * frame.distance / mid.z), next.centre_y, 1e-2F));
}

FOC_TEST(case_stands_in_its_slot_as_seen) {
  // A shelf's cases (turned 78 degrees, as at 85% overlap) and a grid's (facing), in one row and two:
  // seen_share's slots hold each case as seen, its foot on the slot's bottom edge, the tallest row's
  // filling its slot.
  const CaseShape shape;
  const CaseEye eye = picture_eye(1.0F);
  constexpr float kShelfTurn = 1.365F;
  for (const float turn : {0.0F, kShelfTurn}) {
    for (const std::uint32_t rows : {1U, 2U}) {
      BandShape band{.columns = 6, .rows = rows, .across = 0, .down = 6, .overlap = turn > 0.0F ? 85U : 0U};
      band.cases = true;
      const CasePose rest = rest_pose(turn, false);
      band.seen = seen_share(shape, rest, band);
      // Turned, a case is seen taller than its slot is wide (its near side nearer); facing, shorter (125
      // of 142 mm, its top edge seen from above).
      FOC_CHECK(turn > 0.0F ? band.seen > 1.0F : band.seen > 0.88F && band.seen < 0.95F);
      const BandGeometry geometry = band_geometry(band);
      float tallest = 0.0F;
      for (std::uint32_t row = 0; row < rows; ++row) {
        const Box& slot = geometry.history.at(row);
        const Box seen = case_bounds(shape, standing_frame(shape, slot, eye, rest), rest);
        FOC_CHECK(near(seen.bottom, slot.bottom) && seen.top >= slot.top - 0.5F);
        tallest = std::max(tallest, seen.height() / slot.height());
      }
      FOC_CHECK(near(tallest, 1.0F, 0.005F));
    }
  }
}

FOC_TEST(case_tile_holds_every_pose_within_reach) {
  const CaseShape shape;
  const Box slot{.left = 39.0F, .top = 739.0F, .right = 189.0F, .bottom = 889.0F};
  const CaseFrame frame = case_frame(shape, slot);
  // Poses through the whole reach: each axis at shares of it, every combination.
  constexpr std::array<float, 7> kShares{-1.0F, -0.8F, -0.45F, 0.0F, 0.3F, 0.7F, 1.0F};
  for (const float tilt : {0.0F, 18.0F, 40.0F}) {
    for (const Liveliness liveliness : {Liveliness::Off, Liveliness::Subtle, Liveliness::Lively}) {
      for (const bool opening : {false, true}) {
        const CasePose rest = rest_pose(tilt * kRadiansPerDegree, opening);
        const CasePose reach = motion_reach(liveliness);
        const Box tile = case_tile(shape, frame, rest, reach);
        FOC_CHECK(same(tile.left, std::floor(tile.left)) && same(tile.bottom, std::ceil(tile.bottom)));
        for (const float turn : kShares) {
          for (const float tip : kShares) {
            for (const float roll : kShares) {
              const CasePose pose{.turn = rest.turn + (reach.turn * turn),
                                  .tip = rest.tip + (reach.tip * tip),
                                  .roll = rest.roll + (reach.roll * roll)};
              const Box bounds = case_bounds(shape, frame, pose);
              FOC_CHECK(bounds.left >= tile.left && bounds.right <= tile.right && bounds.top >= tile.top &&
                        bounds.bottom <= tile.bottom);
            }
          }
        }
      }
    }
  }
}

// How far past its slot a case reaches in any pose within `reach` of `rest`, shares of the slot's side.
struct Past {
  float sideways = 0.0F;  // left and right together: what two neighbors in a row need between them
  float upright = 0.0F;   // top and bottom together: what two in a column need
};
Past past_slot(const CaseShape& shape, const CasePose& rest, const CasePose& reach) {
  const Box slot{.left = 0.0F, .top = 0.0F, .right = 1000.0F, .bottom = 1000.0F};
  const CaseFrame frame = case_frame(shape, slot);
  Box most{.left = slot.right, .top = slot.bottom, .right = slot.left, .bottom = slot.top};
  constexpr std::array<float, 5> kShares{-1.0F, -0.5F, 0.0F, 0.5F, 1.0F};
  for (const float turn : kShares) {
    for (const float tip : kShares) {
      for (const float roll : kShares) {
        const Box bounds = case_bounds(shape, frame,
                                       CasePose{.turn = rest.turn + (reach.turn * turn),
                                                .tip = rest.tip + (reach.tip * tip),
                                                .roll = rest.roll + (reach.roll * roll)});
        most = Box{.left = std::min(most.left, bounds.left),
                   .top = std::min(most.top, bounds.top),
                   .right = std::max(most.right, bounds.right),
                   .bottom = std::max(most.bottom, bounds.bottom)};
      }
    }
  }
  return Past{.sideways = (most.width() / slot.width()) - 1.0F,
              .upright = (most.height() / slot.height()) - 1.0F};
}

FOC_TEST(case_neighbors_never_touch_at_the_usual_spacing) {
  // The usual thickness (10.4 mm) with each thickness step for more discs (+8, +16, +24 mm).
  constexpr float kUsualTilt = 20.0F * kRadiansPerDegree;
  constexpr float kPercent = 100.0F;
  for (const float more_discs : {0.0F, 8.0F, 16.0F, 24.0F}) {
    CaseShape shape;
    shape.thickness += more_discs;
    for (const Liveliness liveliness : {Liveliness::Off, Liveliness::Subtle, Liveliness::Lively}) {
      for (const bool opening : {false, true}) {
        const Past past = past_slot(shape, rest_pose(kUsualTilt, opening), motion_reach(liveliness));
        FOC_CHECK(past.sideways * kPercent < static_cast<float>(foc::video::layout::kUsualAcross));
        FOC_CHECK(past.upright * kPercent < static_cast<float>(foc::video::layout::kUsualDown));
      }
    }
  }
}

FOC_TEST(case_outline_inset_moves_every_edge_in) {
  // A square either way round: 1 in on every side.
  for (const bool reversed : {false, true}) {
    CaseOutline square;
    square.count = 4;
    square.points = {CaseOutline::Point{.x = 0.0F, .y = 0.0F}, CaseOutline::Point{.x = 10.0F, .y = 0.0F},
                     CaseOutline::Point{.x = 10.0F, .y = 10.0F}, CaseOutline::Point{.x = 0.0F, .y = 10.0F}};
    if (reversed) {
      std::swap(square.points[1], square.points[3]);
    }
    const CaseOutline in = inset_outline(square, 1.0F);
    FOC_CHECK(in.count == 4);
    for (std::size_t at = 0; at < in.count; ++at) {
      FOC_CHECK(near(in.points.at(at).x, square.points.at(at).x < 5.0F ? 1.0F : 9.0F, 1e-4F) &&
                near(in.points.at(at).y, square.points.at(at).y < 5.0F ? 1.0F : 9.0F, 1e-4F));
    }
    // More than half its width in: nothing left.
    FOC_CHECK(inset_outline(square, 6.0F).count == 0);
  }
  // A turned case's outline: every point inside the outline, the edges moved in by as much.
  const CaseShape shape;
  const CaseFrame frame =
      case_frame(shape, Box{.left = 100.0F, .top = 50.0F, .right = 400.0F, .bottom = 350.0F});
  const CaseOutline outline = case_outline(shape, frame, CasePose{.turn = 0.5F, .tip = 0.2F, .roll = 0.1F});
  const CaseOutline in = inset_outline(outline, 3.0F);
  FOC_CHECK(in.count == outline.count);
  for (std::size_t at = 0; at < in.count; ++at) {
    // Its distance from each edge line of the outline: at least 3 (exactly 3 from its own two).
    const CaseOutline::Point here = in.points.at(at);
    float least = 1e30F;
    for (std::size_t edge = 0; edge < outline.count; ++edge) {
      const CaseOutline::Point from = outline.points.at(edge);
      const CaseOutline::Point to = outline.points.at((edge + 1) % outline.count);
      const float length = std::hypot(to.x - from.x, to.y - from.y);
      least = std::min(
          least,
          std::abs(((to.x - from.x) * (here.y - from.y)) - ((to.y - from.y) * (here.x - from.x))) / length);
    }
    FOC_CHECK(near(least, 3.0F, 1e-2F));
  }
}

FOC_TEST(case_turned_shows_its_spine) {
  // Turned by the tilt, the hinge side comes forward (nearer, larger) - or the opening side.
  const CaseShape shape;
  const Box slot{.left = 470.0F, .top = 746.0F, .right = 770.0F, .bottom = 1046.0F};
  const CaseFrame frame = case_frame(shape, slot);
  const CasePose hinge = rest_pose(20.0F * kRadiansPerDegree, false);
  const CasePose opening = rest_pose(20.0F * kRadiansPerDegree, true);
  const auto spine_width = [&](const CasePose& pose, float across) {
    return std::fabs(project(shape, frame, pose, Vec3{.x = across, .y = 60.0F, .z = 0.0F}).x -
                     project(shape, frame, pose, Vec3{.x = across, .y = 60.0F, .z = shape.thickness}).x);
  };
  FOC_CHECK(project(shape, frame, hinge, Vec3{.x = 0.0F, .y = 60.0F}).depth <
            project(shape, frame, hinge, Vec3{.x = shape.width, .y = 60.0F}).depth);
  FOC_CHECK(project(shape, frame, opening, Vec3{.x = shape.width, .y = 60.0F}).depth <
            project(shape, frame, opening, Vec3{.x = 0.0F, .y = 60.0F}).depth);
  // The near side's thickness is seen: some pixels wide (a 300-pixel case turned 20 degrees: ~5).
  FOC_CHECK(spine_width(hinge, 0.0F) > 4.5F);
  FOC_CHECK(spine_width(opening, shape.width) > 4.5F);
  // Twice the turn, more than twice the spine.
  const CasePose more = rest_pose(40.0F * kRadiansPerDegree, false);
  FOC_CHECK(spine_width(more, 0.0F) > 2.0F * spine_width(hinge, 0.0F));
}

// The shadow's outline: the case's own shape as seen, not its bounding box - a turned, rolled case's
// outline is no box, holds every corner seen, and stays within the bounds.
FOC_TEST(case_outline_follows_the_pose) {
  const CaseShape shape;
  const Box slot{.left = 470.0F, .top = 746.0F, .right = 770.0F, .bottom = 1046.0F};
  const CaseFrame frame = case_frame(shape, slot);
  const auto area = [](const CaseOutline& outline) {
    float twice = 0.0F;
    for (std::size_t at = 0; at < outline.count; ++at) {
      const CaseOutline::Point& one = outline.points.at(at);
      const CaseOutline::Point& next = outline.points.at((at + 1) % outline.count);
      twice += (one.x * next.y) - (next.x * one.y);
    }
    return std::fabs(twice) / 2.0F;
  };
  const auto holds = [](const CaseOutline& outline, const Seen& point) {
    // (Inside a convex outline: on the same side of every edge.)
    bool left = false;
    bool right = false;
    for (std::size_t at = 0; at < outline.count; ++at) {
      const CaseOutline::Point& one = outline.points.at(at);
      const CaseOutline::Point& next = outline.points.at((at + 1) % outline.count);
      const float side = ((next.x - one.x) * (point.y - one.y)) - ((next.y - one.y) * (point.x - one.x));
      left = left || side > 0.01F;
      right = right || side < -0.01F;
    }
    return !(left && right);
  };
  // Unturned: the front's square (the back, further, is inside it).
  const CaseOutline square = case_outline(shape, frame, CasePose{});
  const Box bounds = case_bounds(shape, frame, CasePose{});
  FOC_CHECK(square.count == 4);
  FOC_CHECK(std::fabs(area(square) - (bounds.width() * bounds.height())) < 1.0F);
  // Turned, tipped and rolled: no box, every corner inside, within the bounds.
  const CasePose pose{
      .turn = 20.0F * kRadiansPerDegree, .tip = 6.0F * kRadiansPerDegree, .roll = 8.0F * kRadiansPerDegree};
  const CaseOutline turned = case_outline(shape, frame, pose);
  const Box turned_bounds = case_bounds(shape, frame, pose);
  FOC_CHECK(turned.count >= 4 && turned.count <= 6);
  FOC_CHECK(area(turned) < 0.9F * turned_bounds.width() * turned_bounds.height());
  for (std::size_t at = 0; at < turned.count; ++at) {
    const CaseOutline::Point& point = turned.points.at(at);
    FOC_CHECK(point.x >= turned_bounds.left - 0.01F && point.x <= turned_bounds.right + 0.01F &&
              point.y >= turned_bounds.top - 0.01F && point.y <= turned_bounds.bottom + 0.01F);
  }
  for (const float across : {0.0F, shape.width}) {
    for (const float down : {0.0F, shape.height}) {
      for (const float deep : {0.0F, shape.thickness}) {
        FOC_CHECK(holds(turned, project(shape, frame, pose, Vec3{.x = across, .y = down, .z = deep})));
      }
    }
  }
}

// The light's way, from it to the wall (unit).
Vec3 light_way() {
  const float length = std::sqrt((kTowardLight.x * kTowardLight.x) + (kTowardLight.y * kTowardLight.y) +
                                 (kTowardLight.z * kTowardLight.z));
  return Vec3{.x = -kTowardLight.x / length, .y = -kTowardLight.y / length, .z = -kTowardLight.z / length};
}

// Every turn of a convex outline the same way.
bool convex(const CaseShadow& shadow) {
  bool left = false;
  bool right = false;
  for (std::size_t at = 0; at < shadow.count; ++at) {
    const CaseShadow::Point& one = shadow.points.at(at);
    const CaseShadow::Point& next = shadow.points.at((at + 1) % shadow.count);
    const CaseShadow::Point& after = shadow.points.at((at + 2) % shadow.count);
    const float turn = ((next.x - one.x) * (after.y - one.y)) - ((next.y - one.y) * (after.x - one.x));
    left = left || turn > 0.01F;
    right = right || turn < -0.01F;
  }
  return !(left && right);
}

FOC_TEST(case_shadow_falls_along_the_light_onto_the_wall) {
  const CaseShape shape;
  const Box slot{.left = 470.0F, .top = 746.0F, .right = 770.0F, .bottom = 1046.0F};
  const CaseFrame frame = case_frame(shape, slot);
  const Vec3 way = light_way();
  // Unturned: the back's corners a gap from the wall, the front's a case's thickness more; the front
  // and the back moved apart along the light: six corners round.
  const CaseShadow flat = case_shadow(shape, frame, CasePose{}, kWallLight);
  FOC_CHECK(flat.count == 6 && convex(flat));
  float least = 1e9F;
  float most = 0.0F;
  Box bounds{.left = 1e9F, .top = 1e9F, .right = -1e9F, .bottom = -1e9F};
  for (std::size_t at = 0; at < flat.count; ++at) {
    const CaseShadow::Point& point = flat.points.at(at);
    least = std::min(least, point.travel);
    most = std::max(most, point.travel);
    bounds = Box{.left = std::min(bounds.left, point.x),
                 .top = std::min(bounds.top, point.y),
                 .right = std::max(bounds.right, point.x),
                 .bottom = std::max(bounds.bottom, point.y)};
  }
  FOC_CHECK(near(least, kWallLight.gap / way.z, 1e-3F) &&
            near(most, (kWallLight.gap + shape.thickness) / way.z, 1e-3F));
  // Moved from the case's middle along the light's way across the wall: right and down, in its ratio.
  const float moved_x = ((bounds.left + bounds.right) / 2.0F) - frame.centre_x;
  const float moved_y = ((bounds.top + bounds.bottom) / 2.0F) - frame.centre_y;
  FOC_CHECK(moved_x > 0.0F && moved_y > 0.0F && near(moved_x / moved_y, way.x / way.y, 1e-3F));
  // Turned far (a shelf's spine out): no corner behind the wall, the hull still convex.
  const CaseShadow turned =
      case_shadow(shape, frame, CasePose{.turn = 80.0F * kRadiansPerDegree, .tip = 0.1F}, kWallLight);
  FOC_CHECK(turned.count >= 4 && convex(turned));
  for (std::size_t at = 0; at < turned.count; ++at) {
    FOC_CHECK(turned.points.at(at).travel >= (kWallLight.gap / way.z) - 1e-3F);
  }
  // A light from behind the case casts nothing on the wall.
  FOC_CHECK(case_shadow(shape, frame, CasePose{}, WallLight{.toward = Vec3{.x = 0.1F, .y = -0.3F, .z = 0.9F}})
                .count == 0);
}

FOC_TEST(case_shadow_tile_holds_every_pose_within_reach) {
  const CaseShape shape;
  const Box slot{.left = 39.0F, .top = 739.0F, .right = 189.0F, .bottom = 889.0F};
  const CaseFrame frame = case_frame(shape, slot);
  constexpr std::array<float, 5> kShares{-1.0F, -0.6F, 0.0F, 0.45F, 1.0F};
  for (const float tilt : {0.0F, 40.0F, 80.0F}) {
    const CasePose rest = rest_pose(tilt * kRadiansPerDegree, false);
    const CasePose reach = motion_reach(Liveliness::Lively);
    const Box tile = case_shadow_tile(shape, frame, rest, reach, kWallLight, 0.0F);
    const Box softened = case_shadow_tile(shape, frame, rest, reach, kWallLight, 0.4F);
    // (The footprint widened by the occlusion's reach is in it.)
    const CaseShadow at_rest = case_shadow(shape, frame, rest, kWallLight);
    const float around = occlusion_reach(at_rest, kWallLight) * at_rest.pixels_a_millimetre;
    FOC_CHECK(tile.left <= at_rest.footprint.left - around + 0.01F &&
              tile.bottom >= at_rest.footprint.bottom + around - 0.01F);
    FOC_CHECK(softened.left <= tile.left && softened.right >= tile.right && softened.bottom >= tile.bottom);
    FOC_CHECK(!tile.empty());
    for (const float turn : kShares) {
      for (const float tip : kShares) {
        for (const float roll : kShares) {
          const CaseShadow shadow = case_shadow(shape, frame,
                                                CasePose{.turn = rest.turn + (reach.turn * turn),
                                                         .tip = rest.tip + (reach.tip * tip),
                                                         .roll = rest.roll + (reach.roll * roll)},
                                                kWallLight);
          for (std::size_t at = 0; at < shadow.count; ++at) {
            // (Between the poses tried, the tile is a little short at most: a pixel.)
            FOC_CHECK(
                shadow.points.at(at).x >= tile.left - 1.0F && shadow.points.at(at).x <= tile.right + 1.0F &&
                shadow.points.at(at).y >= tile.top - 1.0F && shadow.points.at(at).y <= tile.bottom + 1.0F);
          }
        }
      }
    }
  }
}

// The same by counting: rays from `point` spread as the cosine weights them (a grid on the unit disc
// raised onto the half sphere over the wall), the share that meet the box (its six faces' planes).
float counted_occlusion(const std::array<Vec3, 8>& box, Vec3 point, Vec3 normal = kFacingCamera) {
  // The surface's axes: two square to its normal.
  const Vec3 helper = std::fabs(normal.y) < 0.9F ? Vec3{.y = 1.0F} : Vec3{.x = 1.0F};
  Vec3 first{.x = (helper.y * normal.z) - (helper.z * normal.y),
             .y = (helper.z * normal.x) - (helper.x * normal.z),
             .z = (helper.x * normal.y) - (helper.y * normal.x)};
  const float first_length = std::sqrt((first.x * first.x) + (first.y * first.y) + (first.z * first.z));
  first = Vec3{.x = first.x / first_length, .y = first.y / first_length, .z = first.z / first_length};
  const Vec3 second{.x = (normal.y * first.z) - (normal.z * first.y),
                    .y = (normal.z * first.x) - (normal.x * first.z),
                    .z = (normal.x * first.y) - (normal.y * first.x)};
  static constexpr std::array<std::array<std::size_t, 4>, 6> kFaces{
      {{0, 2, 6, 4}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 1, 3, 2}, {4, 5, 7, 6}}};
  Vec3 middle;
  for (const Vec3& corner : box) {
    middle = Vec3{.x = middle.x + (corner.x / 8.0F),
                  .y = middle.y + (corner.y / 8.0F),
                  .z = middle.z + (corner.z / 8.0F)};
  }
  struct Plane {
    Vec3 out;
    float at = 0.0F;
  };
  std::array<Plane, 6> planes{};
  for (std::size_t face = 0; face < kFaces.size(); ++face) {
    Vec3 centre;
    for (const std::size_t at : kFaces.at(face)) {
      centre = Vec3{.x = centre.x + (box.at(at).x / 4.0F),
                    .y = centre.y + (box.at(at).y / 4.0F),
                    .z = centre.z + (box.at(at).z / 4.0F)};
    }
    const Vec3 out{.x = centre.x - middle.x, .y = centre.y - middle.y, .z = centre.z - middle.z};
    planes.at(face) = Plane{.out = out, .at = (out.x * centre.x) + (out.y * centre.y) + (out.z * centre.z)};
  }
  constexpr int kSteps = 600;
  int rays = 0;
  int met = 0;
  for (int row = 0; row < kSteps; ++row) {
    for (int column = 0; column < kSteps; ++column) {
      const double first_share = (((column + 0.5) / kSteps) * 2.0) - 1.0;
      const double second_share = (((row + 0.5) / kSteps) * 2.0) - 1.0;
      if ((first_share * first_share) + (second_share * second_share) >= 1.0) {
        continue;
      }
      ++rays;
      const double up = std::sqrt(1.0 - (first_share * first_share) - (second_share * second_share));
      const auto wide = [](float value) { return static_cast<double>(value); };
      const double way_x =
          (first_share * wide(first.x)) + (second_share * wide(second.x)) + (up * wide(normal.x));
      const double way_y =
          (first_share * wide(first.y)) + (second_share * wide(second.y)) + (up * wide(normal.y));
      const double way_z =
          (first_share * wide(first.z)) + (second_share * wide(second.z)) + (up * wide(normal.z));
      double enter = 0.0;
      double leave = 1e30;
      for (const Plane& plane : planes) {
        const double along = (static_cast<double>(plane.out.x) * way_x) +
                             (static_cast<double>(plane.out.y) * way_y) +
                             (static_cast<double>(plane.out.z) * way_z);
        const auto room = static_cast<double>(
            plane.at - ((plane.out.x * point.x) + (plane.out.y * point.y) + (plane.out.z * point.z)));
        if (along > 0.0) {
          leave = std::min(leave, room / along);
        } else if (along < 0.0) {
          enter = std::max(enter, room / along);
        } else if (room < 0.0) {
          leave = -1.0;
        }
      }
      met += enter <= leave ? 1 : 0;
    }
  }
  return static_cast<float>(met) / static_cast<float>(rays);
}

FOC_TEST(case_occlusion_on_the_wall_is_exact) {
  const CaseShape shape;
  const Box slot{.left = 0.0F, .top = 0.0F, .right = 300.0F, .bottom = 300.0F};
  const CaseFrame frame = case_frame(shape, slot);
  for (const CasePose& pose :
       {CasePose{}, CasePose{.turn = 35.0F * kRadiansPerDegree, .tip = 0.1F, .roll = 0.05F},
        CasePose{.turn = 80.0F * kRadiansPerDegree}}) {
    const CaseShadow shadow = case_shadow(shape, frame, pose, kWallLight);
    const float width = shadow.footprint.width() / shadow.pixels_a_millimetre;
    const float height = shadow.footprint.height() / shadow.pixels_a_millimetre;
    // Behind the middle, at the footprint's edges and corner, a little and far past them.
    for (const auto& [across, down] :
         {std::pair{0.0F, 0.0F}, std::pair{0.5F, 0.0F}, std::pair{0.0F, 0.5F}, std::pair{0.5F, 0.5F},
          std::pair{0.6F, 0.1F}, std::pair{0.1F, 0.7F}, std::pair{1.5F, 0.0F}, std::pair{-0.55F, -0.4F}}) {
      const Vec3 point{.x = across * width, .y = down * height, .z = shadow.wall};
      FOC_CHECK(
          near(box_occlusion(shadow.box, point, kFacingCamera), counted_occlusion(shadow.box, point), 0.01F));
    }
  }
  // Seen from the picture: behind the middle of an unturned case, nearly all of the sky hidden; at
  // its edge about half; past its reach, under the floor.
  const CaseShadow flat = case_shadow(shape, frame, CasePose{}, kWallLight);
  FOC_CHECK(wall_occlusion(flat, frame.centre_x, frame.centre_y) > 0.95F);
  const float edge = wall_occlusion(flat, flat.footprint.right, frame.centre_y);
  FOC_CHECK(edge > 0.3F && edge < 0.6F);
  const float reach = occlusion_reach(flat, kWallLight);
  FOC_CHECK(reach > 0.0F && reach < kWallLight.most);
  FOC_CHECK(wall_occlusion(flat, flat.footprint.right + (reach * flat.pixels_a_millimetre), frame.centre_y) <
            kWallLight.floor);
  FOC_CHECK(wall_occlusion(flat, flat.footprint.right + (reach * flat.pixels_a_millimetre * 0.5F),
                           frame.centre_y) > 0.0F);
  // Turned far, the case stands far off the wall: its reach is held to the most.
  const CaseShadow spine = case_shadow(shape, frame, CasePose{.turn = 80.0F * kRadiansPerDegree}, kWallLight);
  FOC_CHECK(spine.standing > 100.0F && near(occlusion_reach(spine, kWallLight), kWallLight.most, 1e-3F));
}

FOC_TEST(case_on_case_light_and_occlusion) {
  const CaseShape shape;
  const CaseFrame frame =
      case_frame(shape, Box{.left = 0.0F, .top = 0.0F, .right = 300.0F, .bottom = 300.0F});
  const CaseShadow one = case_shadow(shape, frame, CasePose{.turn = 0.7F}, kWallLight);
  // A neighbor in the picture, as big, 150 pixels right: its middle that far right in one's view.
  CaseShadow other = one;
  other.centre_x += 150.0F;
  const std::array<Vec3, 8> moved = neighbor_box(one, other, frame.distance);
  Vec3 middle;
  for (const Vec3& corner : moved) {
    middle = Vec3{.x = middle.x + (corner.x / 8.0F),
                  .y = middle.y + (corner.y / 8.0F),
                  .z = middle.z + (corner.z / 8.0F)};
  }
  FOC_CHECK(near(middle.x, 150.0F / frame.scale, 1e-3F) && near(middle.y, 0.0F, 1e-3F) &&
            near(middle.z, frame.distance, 1e-3F));
  // Seen from a surface tilted toward it, the box's occlusion is as counted.
  const float tilt = 0.5F;
  const Vec3 tilted{.x = std::sin(tilt), .y = 0.0F, .z = -std::cos(tilt)};
  for (const Vec3 point : {Vec3{.x = 0.0F, .y = 0.0F, .z = frame.distance + 40.0F},
                           Vec3{.x = 40.0F, .y = 30.0F, .z = frame.distance + 60.0F}}) {
    FOC_CHECK(near(box_occlusion(moved, point, tilted), counted_occlusion(moved, point, tilted), 0.01F));
  }
  // Its broad faces only: as much straight in front of one, never more, a little less off its rim.
  // (Behind its back along its own depth, facing it: only the back is seen.)
  const Vec3 depth{.x = moved[4].x - moved[0].x, .y = moved[4].y - moved[0].y, .z = moved[4].z - moved[0].z};
  const float thick = std::sqrt((depth.x * depth.x) + (depth.y * depth.y) + (depth.z * depth.z));
  const Vec3 back_way{.x = depth.x / thick, .y = depth.y / thick, .z = depth.z / thick};
  const float past = (thick / 2.0F) + 20.0F;
  const Vec3 facing_back{.x = middle.x + (back_way.x * past),
                         .y = middle.y + (back_way.y * past),
                         .z = middle.z + (back_way.z * past)};
  const Vec3 toward_it{.x = -back_way.x, .y = -back_way.y, .z = -back_way.z};
  FOC_CHECK(broad_occlusion(moved, facing_back, toward_it) > 0.5F &&
            near(broad_occlusion(moved, facing_back, toward_it), box_occlusion(moved, facing_back, toward_it),
                 1e-5F));
  for (const Vec3 point : {Vec3{.x = 0.0F, .y = 0.0F, .z = frame.distance + 40.0F},
                           Vec3{.x = 40.0F, .y = 30.0F, .z = frame.distance + 60.0F}}) {
    FOC_CHECK(broad_occlusion(moved, point, tilted) <= box_occlusion(moved, point, tilted) + 1e-6F);
  }
  // The light past a box: none straight behind it, all far beside it or with the box away from the
  // light; half at its silhouette's edge.
  const Vec3 way = light_way();  // (from the light)
  const BoxSilhouette seen = box_silhouette(moved, kTowardLight);
  FOC_CHECK(seen.count >= 4);
  const Vec3 behind{
      .x = middle.x + (way.x * 60.0F), .y = middle.y + (way.y * 60.0F), .z = middle.z + (way.z * 60.0F)};
  FOC_CHECK(light_past(seen, behind, 0.05F) < 0.01F);  // (a small light: no light behind it)
  FOC_CHECK(light_past(seen, behind, kWallLight.spread) < 0.5F);
  const Vec3 before{
      .x = middle.x - (way.x * 60.0F), .y = middle.y - (way.y * 60.0F), .z = middle.z - (way.z * 60.0F)};
  FOC_CHECK(light_past(seen, before, kWallLight.spread) > 0.99F);
  FOC_CHECK(light_past(seen, Vec3{.x = middle.x + 500.0F, .y = middle.y, .z = middle.z + 60.0F},
                       kWallLight.spread) > 0.99F);
  // (A silhouette's corner, carried 60 mm away from the light: on its edge.)
  const BoxSilhouette::Point& corner = seen.points.at(0);
  const Vec3 on_edge{
      .x = (corner.x * seen.across.x) + (corner.y * seen.down.x) + ((corner.along - 60.0F) * seen.toward.x),
      .y = (corner.x * seen.across.y) + (corner.y * seen.down.y) + ((corner.along - 60.0F) * seen.toward.y),
      .z = (corner.x * seen.across.z) + (corner.y * seen.down.z) + ((corner.along - 60.0F) * seen.toward.z)};
  const float edge = light_past(seen, on_edge, kWallLight.spread);
  FOC_CHECK(edge > 0.3F && edge < 0.7F);
}

FOC_TEST(case_motion_stays_within_its_reach) {
  const CasePose rest = rest_pose(18.0F * kRadiansPerDegree, false);
  // Off: at rest, always.
  for (const double seconds : {0.0, 1.5, 100.0}) {
    const CasePose still = case_pose(rest, Liveliness::Off, 1.0F, 3, seconds);
    FOC_CHECK(same(still.turn, rest.turn) && same(still.tip, rest.tip) && same(still.roll, rest.roll));
  }
  for (const Liveliness liveliness : {Liveliness::Subtle, Liveliness::Lively}) {
    const CasePose reach = motion_reach(liveliness);
    FOC_CHECK(reach.turn > 0.0F && reach.tip > 0.0F && reach.roll > 0.0F);
    float most_turn = 0.0F;
    for (std::uint32_t slot = 0; slot < 25; ++slot) {
      for (int tick = 0; tick < 600; ++tick) {
        const double seconds = tick / 30.0;
        const CasePose pose = case_pose(rest, liveliness, 1.0F, slot, seconds);
        FOC_CHECK(std::fabs(pose.turn - rest.turn) <= reach.turn + 1e-6F);
        FOC_CHECK(std::fabs(pose.tip - rest.tip) <= reach.tip + 1e-6F);
        FOC_CHECK(std::fabs(pose.roll - rest.roll) <= reach.roll + 1e-6F);
        most_turn = std::max(most_turn, std::fabs(pose.turn - rest.turn));
        // Gently: a frame's step is small (at 30 a second, under a tenth of a degree Subtle, a
        // quarter Lively).
        const CasePose next = case_pose(rest, liveliness, 1.0F, slot, seconds + (1.0 / 30.0));
        const float most_step = (liveliness == Liveliness::Subtle ? 0.1F : 0.25F) * kRadiansPerDegree;
        FOC_CHECK(std::fabs(next.turn - pose.turn) < most_step);
      }
    }
    FOC_CHECK(most_turn > reach.turn * 0.9F);  // it does move, to its reach
    // Neighbours are not in step.
    FOC_CHECK(std::fabs(case_pose(rest, liveliness, 1.0F, 0, 2.0).turn -
                        case_pose(rest, liveliness, 1.0F, 1, 2.0).turn) > 1e-4F);
  }
  FOC_CHECK(motion_reach(Liveliness::Lively).turn > motion_reach(Liveliness::Subtle).turn);
}

// The visualizer lights the cases never when off, always when always, and with motion only while
// they move - so that, still, it never has the band drawn anew in every picture unless so chosen.
FOC_TEST(case_visual_light_follows_the_choice_and_the_motion) {
  for (const Liveliness liveliness : {Liveliness::Off, Liveliness::Subtle, Liveliness::Lively}) {
    const bool moves = liveliness != Liveliness::Off;
    FOC_CHECK(!visual_lights(VisualLight::Off, liveliness));
    FOC_CHECK(visual_lights(VisualLight::WithMotion, liveliness) == moves);
    FOC_CHECK(visual_lights(VisualLight::Always, liveliness));
  }
}

FOC_TEST(case_ribs_bend_the_edge_normal) {
  using foc::video::layout::rib_normal;
  using foc::video::layout::rib_slope;
  const Vec3 up{.x = 0.0F, .y = -1.0F, .z = 0.0F};
  const Vec3 across{.x = 1.0F, .y = 0.0F, .z = 0.0F};
  constexpr float kPitch = 2.0F;
  constexpr float kDepth = 0.3F;
  constexpr float kFine = 0.1F;  // a millimetre over 10 pixels: the ribs fully there
  // Up the first half of each pitch, down the second: slope +-2 depth / pitch.
  FOC_CHECK(near(rib_slope(0.5F, kPitch, kDepth, kFine), 2.0F * kDepth / kPitch, 1e-5F));
  FOC_CHECK(near(rib_slope(1.5F, kPitch, kDepth, kFine), -2.0F * kDepth / kPitch, 1e-5F));
  FOC_CHECK(near(rib_slope(2.5F, kPitch, kDepth, kFine), rib_slope(0.5F, kPitch, kDepth, kFine), 1e-5F));
  FOC_CHECK(near(rib_slope(-1.5F, kPitch, kDepth, kFine), rib_slope(0.5F, kPitch, kDepth, kFine), 1e-5F));
  // The bent normal: unit, leaning against the slope, the same on both halves but mirrored.
  const Vec3 rising = rib_normal(0.5F, kPitch, kDepth, kFine, up, across);
  const Vec3 falling = rib_normal(1.5F, kPitch, kDepth, kFine, up, across);
  FOC_CHECK(
      near(std::sqrt((rising.x * rising.x) + (rising.y * rising.y) + (rising.z * rising.z)), 1.0F, 1e-5F));
  FOC_CHECK(rising.x < 0.0F && falling.x > 0.0F && near(rising.x, -falling.x, 1e-6F));
  FOC_CHECK(rising.y < 0.0F && near(rising.y, falling.y, 1e-6F));
  // Its angle: the slope's.
  FOC_CHECK(near(std::atan2(-rising.x, -rising.y), std::atan(2.0F * kDepth / kPitch), 1e-5F));
  // Ribs under two pixels a pitch: none (the plain normal); over six: whole.
  const Vec3 coarse = rib_normal(0.5F, kPitch, kDepth, 1.0F, up, across);  // a millimetre a pixel
  FOC_CHECK(near(coarse.x, 0.0F, 1e-6F) && near(coarse.y, -1.0F, 1e-6F));
  FOC_CHECK(near(rib_slope(0.5F, kPitch, kDepth, kPitch / 6.0F), 2.0F * kDepth / kPitch, 1e-5F));
  // The gloss: rising toward grazing angles, at most the gloss itself.
  using foc::video::layout::sheen;
  FOC_CHECK(sheen(1.0F, 1.0F) < sheen(0.5F, 1.0F) && sheen(0.5F, 1.0F) < sheen(0.0F, 1.0F));
  FOC_CHECK(near(sheen(0.0F, 0.6F), 0.6F, 1e-6F) &&
            near(sheen(1.0F, 1.0F), foc::video::layout::kStraightOn, 1e-6F));
  // Polystyrene's: ((1.59 - 1) / (1.59 + 1))^2; glass's (1.5) a little less.
  FOC_CHECK(near(foc::video::layout::kStraightOn, 0.0519F, 1e-4F));
  FOC_CHECK(near(foc::video::layout::straight_on(1.5F), 0.04F, 1e-6F));
  // The tray from the gap's middle: behind the lid's plate and lip (1.2 + 1.2 + 0.3 mm).
  FOC_CHECK(near(foc::video::layout::tray_from(foc::video::layout::CaseShape{}), 2.7F, 1e-6F));
  FOC_CHECK(same(sheen(0.3F, 0.0F), 0.0F));
}

FOC_TEST(case_inlay_panels_and_text_fit) {
  using foc::video::layout::inlay_layout;
  using foc::video::layout::inlay_panels;
  using foc::video::layout::InlayLayout;
  using foc::video::layout::InlayPanels;
  const CaseShape shape;
  const InlayPanels panels = inlay_panels(shape);
  for (const float scale : {1.25F, 2.5F, 5.0F, 50.0F}) {
    const InlayLayout inlay = inlay_layout(shape, scale, 1024);
    FOC_CHECK(inlay.width <= 1024 && inlay.height <= 1024 && inlay.width > 0 && inlay.height > 0);
    const auto width = static_cast<float>(inlay.width);
    const auto height = static_cast<float>(inlay.height);
    // Three panels side by side across the whole texture, at the mesh's shares.
    FOC_CHECK(same(inlay.left_spine.left, 0.0F) && same(inlay.left_spine.right, inlay.back.left) &&
              same(inlay.back.right, inlay.right_spine.left) && same(inlay.right_spine.right, width));
    FOC_CHECK(near(inlay.left_spine.right / width, panels.left_end, 1e-5F) &&
              near(inlay.back.right / width, panels.right_start, 1e-5F));
    FOC_CHECK(same(inlay.back.height(), height));
    // The spines' text: along the length (the texture's height), across within the narrower spine.
    const float spine = std::min(inlay.left_spine.width(), inlay.right_spine.width());
    FOC_CHECK(inlay.spine_text.left > 0.0F && inlay.spine_text.right < inlay.label_text.left &&
              inlay.label_text.right < height);
    FOC_CHECK(inlay.spine_text.top >= 0.0F && inlay.spine_text.bottom <= spine && inlay.spine_size > 0.0F);
    // The tracklist on the back, its rows within it.
    FOC_CHECK(inlay.tracklist.left > inlay.back.left && inlay.tracklist.right < inlay.back.right);
    FOC_CHECK(inlay.row_height * static_cast<float>(foc::video::layout::kInlayTracks) <=
              inlay.tracklist.height() + 1e-3F);
  }
  // A release's text tells it apart.
  foc::video::layout::ReleaseText one;
  one.spine = L"The Test Signals - Layouts";
  one.label = L"Test Tone - TTR-1";
  foc::video::layout::ReleaseText other = one;
  other.tracks[0] = L"1  Noise";
  other.track_count = 1;
  FOC_CHECK(release_text_key(one) != release_text_key(other) && release_text_key(one) != 0);
  // Its discs too (its case's thickness follows them).
  foc::video::layout::ReleaseText boxed = one;
  boxed.discs = 6;
  FOC_CHECK(release_text_key(boxed) != release_text_key(one));
}

FOC_TEST(scrim_outline_rounds_both_ways) {
  using foc::video::layout::scrim_outline;
  using foc::video::layout::ScrimCorner;
  std::array<ScrimCorner, foc::video::layout::kMostScrimCorners> corners{};
  // One box: four outward corners, clockwise from the top left.
  const std::array<Box, 1> one{Box{.left = 10.0F, .top = 0.0F, .right = 200.0F, .bottom = 60.0F}};
  FOC_CHECK(scrim_outline(one, 8.0F, corners) == 4);
  FOC_CHECK(same(corners[0].x, 10.0F) && same(corners[0].y, 0.0F) && same(corners[1].x, 200.0F) &&
            same(corners[2].y, 60.0F));
  FOC_CHECK(corners[0].outward && corners[1].outward && corners[2].outward && corners[3].outward);
  FOC_CHECK(same(corners[0].radius, 8.0F));
  // A wide line over a narrower one, left-aligned: six corners, one inward.
  const std::array<Box, 2> two{Box{.left = 10.0F, .top = 0.0F, .right = 200.0F, .bottom = 60.0F},
                               Box{.left = 10.0F, .top = 60.0F, .right = 120.0F, .bottom = 100.0F}};
  const std::size_t six = scrim_outline(two, 8.0F, corners);
  FOC_CHECK(six == 6);
  std::size_t inward = 0;
  for (std::size_t at = 0; at < six; ++at) {
    inward += corners.at(at).outward ? 0 : 1;
  }
  FOC_CHECK(inward == 1);
  FOC_CHECK(!corners[3].outward && same(corners[3].x, 120.0F) && same(corners[3].y, 60.0F));
  // Lines as wide as one another: no step; a gap between two is closed; a small step rounds less.
  const std::array<Box, 3> even{Box{.left = 10.0F, .top = 0.0F, .right = 200.0F, .bottom = 60.0F},
                                Box{.left = 10.0F, .top = 60.0F, .right = 200.0F, .bottom = 100.0F},
                                Box{.left = 10.0F, .top = 114.0F, .right = 197.0F, .bottom = 150.0F}};
  const std::size_t made = scrim_outline(even, 8.0F, corners);
  FOC_CHECK(made == 6);
  FOC_CHECK(same(corners[2].y, 100.0F) && same(corners[2].radius, 1.5F) && same(corners[3].radius, 1.5F));
  // Right-aligned lines step on the left instead.
  const std::array<Box, 2> right{Box{.left = 10.0F, .top = 0.0F, .right = 200.0F, .bottom = 60.0F},
                                 Box{.left = 90.0F, .top = 60.0F, .right = 200.0F, .bottom = 100.0F}};
  FOC_CHECK(scrim_outline(right, 8.0F, corners) == 6);
  FOC_CHECK(same(corners[2].x, 200.0F) && same(corners[2].y, 100.0F) && !corners[4].outward &&
            same(corners[4].x, 90.0F));
  // Nothing: no outline.
  FOC_CHECK(scrim_outline(std::array<Box, 1>{Box{}}, 8.0F, corners) == 0);
}

}  // namespace
