// Layout C's jewel cases seen and lit (core/video/layout/case_view.h, case_motion.h, case_light.h,
// inlay.h, scrim_shape.h): the print on the slot's square when unturned; the shader's matrix
// agreeing with the projection; every pose within the reach inside the tile; the motion bounded by
// the setting; the ribs' normal (the shader's twin); the inlay's panels and text; the text's one
// scrim outlined with its corners rounded both ways.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/case_light.h"
#include "core/video/layout/case_motion.h"
#include "core/video/layout/case_view.h"
#include "core/video/layout/inlay.h"
#include "core/video/layout/jewel_case.h"
#include "core/video/layout/scrim_shape.h"
#include "testing.h"

namespace {

using foc::video::layout::Box;
using foc::video::layout::case_bounds;
using foc::video::layout::case_frame;
using foc::video::layout::case_matrices;
using foc::video::layout::case_outline;
using foc::video::layout::case_pose;
using foc::video::layout::case_tile;
using foc::video::layout::CaseFrame;
using foc::video::layout::CaseMatrices;
using foc::video::layout::CaseOutline;
using foc::video::layout::CasePose;
using foc::video::layout::CaseShape;
using foc::video::layout::kRadiansPerDegree;
using foc::video::layout::Liveliness;
using foc::video::layout::motion_reach;
using foc::video::layout::print_corner;
using foc::video::layout::project;
using foc::video::layout::rest_pose;
using foc::video::layout::Seen;
using foc::video::layout::Vec3;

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

FOC_TEST(case_motion_stays_within_its_reach) {
  const CasePose rest = rest_pose(18.0F * kRadiansPerDegree, false);
  // Off: at rest, always.
  for (const double seconds : {0.0, 1.5, 100.0}) {
    const CasePose still = case_pose(rest, Liveliness::Off, 3, seconds);
    FOC_CHECK(same(still.turn, rest.turn) && same(still.tip, rest.tip) && same(still.roll, rest.roll));
  }
  for (const Liveliness liveliness : {Liveliness::Subtle, Liveliness::Lively}) {
    const CasePose reach = motion_reach(liveliness);
    FOC_CHECK(reach.turn > 0.0F && reach.tip > 0.0F && reach.roll > 0.0F);
    float most_turn = 0.0F;
    for (std::uint32_t slot = 0; slot < 25; ++slot) {
      for (int tick = 0; tick < 600; ++tick) {
        const double seconds = tick / 30.0;
        const CasePose pose = case_pose(rest, liveliness, slot, seconds);
        FOC_CHECK(std::fabs(pose.turn - rest.turn) <= reach.turn + 1e-6F);
        FOC_CHECK(std::fabs(pose.tip - rest.tip) <= reach.tip + 1e-6F);
        FOC_CHECK(std::fabs(pose.roll - rest.roll) <= reach.roll + 1e-6F);
        most_turn = std::max(most_turn, std::fabs(pose.turn - rest.turn));
        // Gently: a frame's step is small (at 30 a second, under a tenth of a degree Subtle, a
        // quarter Lively).
        const CasePose next = case_pose(rest, liveliness, slot, seconds + (1.0 / 30.0));
        const float most_step = (liveliness == Liveliness::Subtle ? 0.1F : 0.25F) * kRadiansPerDegree;
        FOC_CHECK(std::fabs(next.turn - pose.turn) < most_step);
      }
    }
    FOC_CHECK(most_turn > reach.turn * 0.9F);  // it does move, to its reach
    // Neighbours are not in step.
    FOC_CHECK(std::fabs(case_pose(rest, liveliness, 0, 2.0).turn - case_pose(rest, liveliness, 1, 2.0).turn) >
              1e-4F);
  }
  FOC_CHECK(motion_reach(Liveliness::Lively).turn > motion_reach(Liveliness::Subtle).turn);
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
