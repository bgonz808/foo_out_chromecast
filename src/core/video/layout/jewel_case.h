// Layout C's 3D style: a CD jewel case made in code
// from its measures - no asset. Two extrusions: the front outline (a rounded rectangle) extruded by
// the lid's thickness, and the spine's cross-section (the lid's lip, the gap, the tray's wall,
// rounded corners) extruded along the case's height; the hinge's knuckles repeated along the spine.
// The ribs of the top and bottom edges are no triangles: the pixel shader bends them into the
// normal (case_light.h has its twin). A few hundred triangles, built once per slot size into a
// vertex buffer. Pure, unit tested.
//
// Model space, in millimetres: x across the front from the spine (0) to the opening side, y down
// from the top, z back from the lid's face (the viewer looks along +z).
#pragma once

#include <cstdint>
#include <vector>

namespace foc::video::layout {

struct Vec3 {
  float x = 0.0F;
  float y = 0.0F;
  float z = 0.0F;
};

// A standard jewel case's measures (millimetres): CaseShape's defaults.
namespace standard_case {
inline constexpr float kWidth = 142.0F;
inline constexpr float kHeight = 125.0F;
inline constexpr float kThickness = 10.4F;
inline constexpr float kCorner = 1.6F;
inline constexpr float kLid = 1.2F;
inline constexpr float kLip = 1.2F;
inline constexpr float kGap = 0.6F;
inline constexpr float kGapDepth = 0.6F;
inline constexpr float kBackCorner = 0.8F;  // (the spine card: the 6.6 mm between the gap and it)
inline constexpr float kPrint = 120.0F;
inline constexpr float kPrintEdge = 4.0F;
inline constexpr float kKnuckleGap = 6.0F;
inline constexpr float kKnuckleRadius = 0.6F;
inline constexpr float kRibPitch = 2.0F;
inline constexpr float kRibDepth = 0.3F;
}  // namespace standard_case

// The case's measures: a standard jewel case (142 x 125 x 10.4 mm) by default.
struct CaseShape {
  float width = standard_case::kWidth;
  float height = standard_case::kHeight;
  float thickness = standard_case::kThickness;
  float corner = standard_case::kCorner;           // the front outline's corners
  float lid = standard_case::kLid;                 // the lid's plate
  float lip = standard_case::kLip;                 // the lid's lip down the spine, behind its plate
  float gap = standard_case::kGap;                 // between the lip and the tray's wall
  float gap_depth = standard_case::kGapDepth;      // how far into the spine the gap goes
  float back_corner = standard_case::kBackCorner;  // the cross-section's two corners at the back
  float print = standard_case::kPrint;             // the cover print: a square under the lid
  float print_edge = standard_case::kPrintEdge;  // from the opening side (the hinge's clear strip: the rest)
  float knuckle_gap = standard_case::kKnuckleGap;  // between the hinge's knuckles, and at both ends
  float knuckle_radius = standard_case::kKnuckleRadius;
  float rib_pitch =
      standard_case::kRibPitch;  // the top and bottom edges' ribs: one this often across, this deep
  float rib_depth = standard_case::kRibDepth;
  std::uint32_t knuckles = 4;
  std::uint32_t corner_steps = 4;  // segments of a rounded corner
  std::uint32_t knuckle_sides = 8;
};

// The tray inside the case: black, as most CD trays are, or clear like the rest.
enum class CaseTray : std::uint8_t { Black, Clear };

// How deep (millimetres from the lid's face) the tray begins: the case's sides and edges in front of
// this are the lid's clear plastic; behind it, the tray shows through them (the gap's middle).
[[nodiscard]] constexpr float tray_from(const CaseShape& shape) noexcept {
  constexpr float kHalf = 0.5F;
  return shape.lid + shape.lip + (shape.gap * kHalf);
}

// What a triangle shows: the shader's material (case_shaders.hlsl's Surface).
enum class CaseSurface : std::uint8_t {
  Print,      // the cover, under the lid
  Inlay,      // the back inlay: its spines behind the tray's walls, its back
  TrayFront,  // behind the lid where the print is not: the inlay's back seen through the tray
  Plastic,    // the tray and the lid's lip: tinted plastic
  Ribbed,     // the top and bottom edges: plastic, ribbed in the shader
  Gap,        // inside the gap between the lid and the tray: plastic in shade
  Lid         // the lid's plate: clear, drawn last over everything else
};

// (36 bytes: the surface one, read as such by the shader's input; the rest unused.)
struct CaseVertex {
  Vec3 position;
  Vec3 normal;  // unit length, outward
  float u = 0.0F;
  float v = 0.0F;
  CaseSurface surface = CaseSurface::Plastic;
};

struct CaseMesh {
  std::vector<CaseVertex> vertices;
  std::vector<std::uint16_t> indices;  // triangles, wound as their normals say (outward)
  std::uint32_t lid_first = 0;         // from this index on: the lid's triangles
};

// The inlay's three panels on its texture, as shares of its width - the spine seen from the hinge's
// side, the back, the spine seen from the opening side - each as wide as what it covers (the same
// pixels a millimetre throughout). inlay.h draws them; the mesh maps them.
struct InlayPanels {
  float left_end = 0.0F;     // [0, left_end): the hinge side's spine
  float right_start = 1.0F;  // [left_end, right_start): the back; [right_start, 1]: the opening side's
};

// The case's corner at the origin and its far corner at (width, height, thickness): its bounds.
[[nodiscard]] constexpr Vec3 case_size(const CaseShape& shape) noexcept {
  return Vec3{.x = shape.width, .y = shape.height, .z = shape.thickness};
}
// The depth of the tray's walls the inlay's spines show through: hinge side, opening side.
[[nodiscard]] float hinge_wall(const CaseShape& shape) noexcept;
[[nodiscard]] float opening_wall(const CaseShape& shape) noexcept;
// Where the print lies: its left and top, in millimetres (z: just under the lid).
[[nodiscard]] Vec3 print_corner(const CaseShape& shape) noexcept;
[[nodiscard]] InlayPanels inlay_panels(const CaseShape& shape) noexcept;

// How many vertices and indices build_case makes for `shape`.
struct CaseCounts {
  std::uint32_t vertices = 0;
  std::uint32_t indices = 0;
};
[[nodiscard]] CaseCounts case_counts(const CaseShape& shape) noexcept;

// The mesh of `shape` into `out` (its vectors reserved to case_counts' sizes, then filled).
void build_case(const CaseShape& shape, CaseMesh& out);

}  // namespace foc::video::layout
