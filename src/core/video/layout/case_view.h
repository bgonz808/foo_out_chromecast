// How a jewel case is seen in its slot (layout C's 3D style): from one camera for all of them, in
// front of the picture's middle (a case's own camera straight in front of it, when asked); unturned, the
// case's middle plane is as wide as the slot - where the flat style puts the cover - and centred across
// it (as seen, it stands on the slot's bottom edge), so that its clear hinge strip never reaches into the
// text or the next slot. Each case
// is drawn into a tile of its own (the slot widened to hold the case in every pose it can take), then
// set into the picture. Pure, unit tested.
#pragma once

#include <array>
#include <cstddef>
#include <span>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/case_light.h"
#include "core/video/layout/case_motion.h"
#include "core/video/layout/jewel_case.h"

namespace foc::video::layout {

// A case's own camera, this many case widths in front of the case's middle.
inline constexpr float kViewDistance = 4.0F;
// The one camera, this many picture heights in front of the cases' middles: with the band below the
// picture's middle, its cases are seen 8-9 degrees from above (their top edges show) and the rows and
// sides each their own way.
inline constexpr float kEyeDistance = 2.0F;

// The one camera all the cases are seen from: the point of the picture it is straight in front of, and
// how far in front (target pixels).
struct CaseEye {
  float x = 0.0F;
  float y = 0.0F;
  float distance = 1.0F;
};
// The one camera, for a picture `scale` target pixels to a canvas unit.
[[nodiscard]] constexpr CaseEye picture_eye(float scale) noexcept {
  constexpr float kMiddle = 0.5F;
  return CaseEye{.x = kCanvasWidth * kMiddle * scale,
                 .y = kCanvasHeight * kMiddle * scale,
                 .distance = kEyeDistance * kCanvasHeight * scale};
}

// A 4 x 4 matrix for row vectors (v' = v M), rows first: HLSL's row_major float4x4 with mul(v, M).
using Matrix4 = std::array<float, 16>;

// Where a case is seen: target pixels a millimetre at its middle's depth, where its middle is in
// the target (pixels), the camera's distance from it (millimetres), and the point of the target the
// camera is straight in front of (pixels).
struct CaseFrame {
  float scale = 1.0F;
  float centre_x = 0.0F;
  float centre_y = 0.0F;
  float distance = 1.0F;
  float eye_x = 0.0F;
  float eye_y = 0.0F;
};

// For a case as wide as `slot` (target pixels), centred in it, when unturned: seen from `eye`; or from
// its own camera, straight in front of it.
[[nodiscard]] CaseFrame case_frame(const CaseShape& shape, const Box& slot, const CaseEye& eye) noexcept;
[[nodiscard]] CaseFrame case_frame(const CaseShape& shape, const Box& slot) noexcept;
// The same, moved up or down so that the case at `rest` is seen standing on the slot's bottom edge:
// below the camera, a case is seen lower the nearer its parts are (a turned case's near side, larger,
// lower).
[[nodiscard]] CaseFrame standing_frame(const CaseShape& shape, const Box& slot, const CaseEye& eye,
                                       const CasePose& rest) noexcept;
// How tall cases at `rest` are seen in `band`'s grid (standing in their slots, from the one camera),
// of their slots' width - in the row that sees them tallest: band_grid's BandShape::seen.
[[nodiscard]] float seen_share(const CaseShape& shape, const CasePose& rest, const BandShape& band) noexcept;

// A point or a direction about the case's middle (millimetres) in `pose`: turned, tipped, then rolled -
// as project() and the shader turn the case.
[[nodiscard]] Vec3 posed(const CasePose& pose, Vec3 point) noexcept;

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
// A convex outline moved in by `by` on every side (each edge moved in, the corners where they meet);
// none (count 0) if nothing would be left.
[[nodiscard]] CaseOutline inset_outline(const CaseOutline& outline, float by) noexcept;

// The wall behind each case and the light on it. The wall's light is part the light's (a broad one,
// far off: its shadows sharp where their light went a little way, soft where it went far) and part
// the sky's, all round (what a case hides of it darkens the wall near it: its occlusion).
struct WallLight {
  Vec3 toward = kTowardLight;  // toward the light (the view's directions; z < 0: in front of the cases)
  float gap = 3.0F;            // the wall, this far behind a case's farthest point (millimetres): pushed back
  float spread = 0.4F;         // a shadow's edge: millimetres of softness each millimetre its light went
  float direct = 0.55F;        // the wall's light that comes from the light; the rest is the sky's
  float floor = 0.02F;         // occlusion less than this shows nothing (taken off all of it)
  float most = 71.0F;          // how far along the wall past the case its occlusion is drawn, at most (mm)
};
inline constexpr WallLight kWallLight{};

// A case's shadow on the wall behind it: its corners carried along the light to the wall, seen, and
// their hull in order round it (target pixels) - a box's shadow exactly. Each point keeps how far its
// light went from the case to the wall (millimetres): the further, the softer the shadow's edge there.
// No points when the light comes from beside or behind the case. And what its occlusion needs
// (wall_occlusion): the case's corners about its middle, the wall's depth, the corners seen straight
// back on the wall.
struct CaseShadow {
  struct Point {
    float x = 0.0F;
    float y = 0.0F;
    float travel = 0.0F;
  };
  static constexpr std::size_t kMostPoints = 8;
  std::array<Point, kMostPoints> points{};
  std::size_t count = 0;
  float pixels_a_millimetre = 0.0F;  // on the wall, as seen
  std::array<Vec3, 8> box{};         // the case's corners about its middle (millimetres, the view's axes)
  float wall = 0.0F;                 // the wall's depth past the case's middle (millimetres)
  float centre_x = 0.0F;             // the case's middle in the target (pixels)
  float centre_y = 0.0F;
  float wall_x = 0.0F;  // the wall's point straight behind the middle, seen (pixels)
  float wall_y = 0.0F;
  float eye_x = 0.0F;  // the point of the target the camera is straight in front of (pixels)
  float eye_y = 0.0F;
  float scale = 0.0F;     // target pixels a millimetre at the middle's depth
  Box footprint;          // the corners seen straight back on the wall (target pixels): their bounds
  float standing = 0.0F;  // how far its nearest corner stands off the wall (millimetres)
};
[[nodiscard]] CaseShadow case_shadow(const CaseShape& shape, const CaseFrame& frame, const CasePose& pose,
                                     const WallLight& light) noexcept;

// How much of the sky a box (its eight corners, corners()' order: bit 0 x, bit 1 y, bit 2 z) hides
// from `point` on a surface facing `normal` (unit): the cosine-weighted share of the half sphere over
// the point it covers, 0 to 1. Exact while the box is wholly over the surface - the faces the point
// sees, each a polygon's form factor (Lambert's sum over its edges); of a face reaching below the
// surface's horizon, nothing (so less than it hides).
[[nodiscard]] float box_occlusion(const std::array<Vec3, 8>& box, Vec3 point, Vec3 normal) noexcept;
// The same of its broad faces only (z: a case's front and back), the rims left out: what a neighbor
// hides of the sky over a case (a third of the work: the rims, 10 millimetres across, hide little).
[[nodiscard]] float broad_occlusion(const std::array<Vec3, 8>& box, Vec3 point, Vec3 normal) noexcept;
// A box's faces, each its corners in order round it (bit 0 x, bit 1 y, bit 2 z): x = 0 and 1, y, z.
inline constexpr std::array<std::array<std::size_t, 4>, 6> kBoxFaces{
    {{0, 2, 6, 4}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 1, 3, 2}, {4, 5, 7, 6}}};
// That of some of its faces.
[[nodiscard]] float faces_occlusion(const std::array<Vec3, 8>& box, Vec3 point, Vec3 normal,
                                    std::span<const std::array<std::size_t, 4>> faces) noexcept;
// On a wall facing the camera (normal -z).
inline constexpr Vec3 kFacingCamera{.x = 0.0F, .y = 0.0F, .z = -1.0F};

// A box as a far light sees it: its corners on the plane across the light (`across` and `down`, unit,
// through the origin), their hull in order round it, each with how far toward the light it lies; and
// the box itself (its middle, its edges' directions, half its size along each).
struct BoxSilhouette {
  struct Point {
    float x = 0.0F;      // along `across`
    float y = 0.0F;      // along `down`
    float along = 0.0F;  // toward the light
  };
  std::array<Point, 8> points{};
  std::size_t count = 0;
  Vec3 across;
  Vec3 down;
  Vec3 toward;  // (unit)
  Vec3 middle;
  std::array<Vec3, 3> axes{};  // (unit: corners()' x, y and z)
  std::array<float, 3> half{};
};
[[nodiscard]] BoxSilhouette box_silhouette(const std::array<Vec3, 8>& box, Vec3 toward_light) noexcept;
// How much of the light reaches `point` past that box, 0 to 1: its silhouette's shadow, its edge soft
// by `spread` times how far the light goes from the box to the point (as the wall's shadow is) - in
// the silhouette, from where the light leaves the box; outside it, from its nearest edge. All of it
// when the box lies away from the light.
[[nodiscard]] float light_past(const BoxSilhouette& silhouette, Vec3 point, float spread) noexcept;
// That for a case's shadow, at a target pixel on the wall.
[[nodiscard]] float wall_occlusion(const CaseShadow& shadow, float across, float down) noexcept;

// A neighbor's corners (`other`'s, its shadow's box) in the view of the case `self` is the shadow
// of: where it is in the picture and how big, as though both stood in one place (millimetres of
// self's view: its middle at (0, 0, frame distance)).
[[nodiscard]] std::array<Vec3, 8> neighbor_box(const CaseShadow& self, const CaseShadow& other,
                                               float distance) noexcept;
// How far along the wall past the footprint (millimetres) the case's occlusion may reach `light`'s
// floor: no further than a wall as tall as the case stands, endless, would (its form factor at a
// distance d: (1 - d / sqrt(d^2 + h^2)) / 2); and no further than light.most.
[[nodiscard]] float occlusion_reach(const CaseShadow& shadow, const WallLight& light) noexcept;

// Where the shadow and occlusion of a case at `rest` moving at most `reach` each way can fall (target
// pixels): the bounds, in every pose between, of its shadow's points each widened by `soft_reach`
// times how far its light went (as seen on the wall: its softened edge's reach), and of its footprint
// widened by its occlusion's reach.
[[nodiscard]] Box case_shadow_tile(const CaseShape& shape, const CaseFrame& frame, const CasePose& rest,
                                   const CasePose& reach, const WallLight& light, float soft_reach) noexcept;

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
