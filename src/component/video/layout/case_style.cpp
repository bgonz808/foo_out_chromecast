#include "case_style.h"

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <d2d1effects.h>
#include <d2d1helper.h>
#include <d3d10.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dwrite.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <span>
#include <string>
#include <utility>

#include "component/video/video_board.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/box_parts.h"
#include "core/video/layout/case_light.h"
#include "core/video/layout/case_motion.h"
#include "core/video/layout/case_room.h"
#include "core/video/layout/case_spacing.h"
#include "core/video/layout/case_thickness.h"
#include "core/video/layout/case_view.h"
#include "core/video/layout/contrast.h"
#include "core/video/layout/face_out.h"
#include "core/video/layout/inlay.h"
#include "core/video/layout/jewel_case.h"
#include "core/video/layout/shadow_scale.h"
#include "core/video/layout/spine.h"

// Bytecode fxc made from case_shaders.hlsl when the component was built.
#include "jewel_case_ps.h"
#include "jewel_case_vs.h"
#include "jewel_cover_vs.h"
#include "jewel_glow_ps.h"
#include "jewel_lid_ps.h"
#include "jewel_lit_ps.h"
#include "jewel_near_ps.h"
#include "jewel_place_vs.h"
#include "jewel_shades_ps.h"
#include "jewel_shadow_ps.h"
#include "jewel_tile1_ps.h"
#include "jewel_tile4_ps.h"

namespace foc::layout {
namespace {

using Microsoft::WRL::ComPtr;
using video::layout::Box;
using video::layout::CasePose;

// The case's look as numbers.
constexpr std::array<float, 4> kTint{0.80F, 0.82F, 0.87F,
                                     0.04F};  // clear plastic, faintly blue; the lid's own cover
constexpr float kShininess = 60.0F;
constexpr float kAmbient = 0.68F;
constexpr std::array<float, 3> kBlank{0.165F, 0.18F, 0.224F};  // a print with no cover
constexpr std::array<float, 3> kBlackTray{0.022F, 0.023F, 0.027F};
constexpr float kThroughClearTray = 0.3F;  // the inlay's share seen through a clear tray's front
constexpr float kThroughBlackTray = 0.02F;
constexpr float kPaperGrey = 0.72F;   // an inlay not drawn
constexpr float kHistoryDim = 0.35F;  // the releases played before: further back in the picture
constexpr float kNextDim = 0.15F;
// The wall and its light: case_view.h's WallLight.
constexpr const video::layout::WallLight& kWall = video::layout::kWallLight;
constexpr float kShadowReach = 2.0F;  // the shadow's quad, past its box: softnesses
// The visualizer's light: its picture's strip nearest the band (a share of its height) averaged into
// so many colors across it, and how strongly they light the cases (1: as much as its own color).
constexpr UINT kGlowColumns = 32;
// The neighbors' light and sky worked out at the tile's size divided by this (case_shaders.hlsl from_half).
constexpr float kNearShrink = 2.0F;
constexpr float kGlowStrip = 0.3F;
constexpr float kVisualStrength = 0.8F;
constexpr float kShadowEdgeFade = 0.06F;       // how far from the band's edge shadows fade out: its height
constexpr std::uint32_t kMostShadowScale = 4;  // the shadows' buffer: at most a pixel to 4 each way
// The inlay: pixels a millimetre as the print's, none over this a side; its colours.
constexpr std::uint32_t kMostInlay = 1024;
constexpr std::uint32_t kSpineColour = 0x1C1E26;
constexpr std::uint32_t kSpineText = 0xE6E8EE;
constexpr std::uint32_t kLabelText = 0xA8AEBC;
constexpr std::uint32_t kPaper = 0xDCD8D0;
constexpr std::uint32_t kInk = 0x2E3038;
constexpr float kBlur = 0.18F;  // the tracklist's blur, of a row's height
constexpr float kLeastBlur = 0.6F;
constexpr float kNominalSize = 12.0F;
constexpr float kRowText = 0.7F;           // a tracklist row's text, of its height
constexpr float kTitleRows = 1.6F;         // the release's line above the tracklist, in rows
constexpr float kLabelSize = 0.85F;        // the label on a spine, of the spine's text
constexpr float kQuarterTurn = 90.0F;      // degrees: the spines' text runs down them
constexpr float kQuarterCircle = 1.5708F;  // radians
// Each phase number: the history's slots, then the next ones', then the current.
constexpr std::uint32_t kCurrentPhase = 2 * video::layout::kMostSlots;
// A rounded corner's segment, at most this many pixels long; the steps' range.
constexpr float kSegmentPixels = 2.0F;
constexpr std::uint32_t kLeastSteps = 2;
constexpr std::uint32_t kMostSteps = 8;
constexpr UINT kSamples = 4;  // a pixel's, when the card has them
constexpr float kPercent = 100.0F;
constexpr float kTenths = 10.0F;

// The shaders' constants (case_shaders.hlsl's Case and Place): whole rows of four.
constexpr std::size_t kNearCases = 2;  // (CaseStyle::Drawn::kMostNear)
constexpr std::size_t kRowFloats = 4;  // a row of the shaders' constants
constexpr std::size_t kCaseTextures =
    4;  // t0-t3: the cover, the inlay, the visualizer's glow, the neighbors'
struct CaseConstants {
  video::layout::Matrix4 to_clip{};
  video::layout::Matrix4 to_view{};
  std::array<float, 4> light{};
  std::array<float, 4> tint{};
  std::array<float, 4> finish{};
  std::array<float, 4> print_crop{};
  std::array<float, 4> look{};
  std::array<float, 4> blank{};
  std::array<float, 4> tray{};
  std::array<float, 4> tray_seen{};
  // The neighbors (Drawn::neighbors): each a row of its box's middle and three of its edges' directions
  // with half its size; its corners in this case's view; its silhouette as the light sees it.
  std::array<float, kRowFloats * 4 * kNearCases> near_box{};
  std::array<float, kRowFloats * 8 * kNearCases> near_corners{};
  std::array<float, kRowFloats * 8 * kNearCases> near_outline{};
  std::array<float, kRowFloats * 2>
      light_plane{};                 // xyz: the light's plane's across, then down; w: the outlines' points
  std::array<float, 4> neighbors{};  // x: how many; y: the light's spread
  std::array<float, 4> above{};      // rgb: the backdrop's light from above (a tint: white, none)
  std::array<float, 4> below{};      // rgb: from below
  std::array<float, 4 * kNearCases> near_reach{};  // where on the tile each neighbor can matter (pixels)
  std::array<float, kRowFloats * 4 * kNearCases>
      over_outline{};              // the outlines of the cases over it (tile pixels)
  std::array<float, 4> over_by{};  // x, y: their points; zw: the tile's size (pixels)
  std::array<float, 4> visual{};   // its light: x: the tile's left less its place's; y: 1 / its width;
                                   // z: its strength (0: none); w: the way to it (y: -1 above)
};
struct PlaceConstants {
  std::array<float, 4> rect{};
  std::array<float, 4> target{};
  std::array<float, 4> shade{};
  std::array<float, 2 * video::layout::CaseShadow::kMostPoints> outline{};  // two points a row
  std::array<float, video::layout::CaseShadow::kMostPoints> softness{};
  std::array<float, 4>
      grid{};  // x: the picture's pixels to the shadows' buffer's; yz: its corner on the picture
  std::array<float, kRowFloats * 8>
      corners{};                     // the case's corners about its middle (millimetres), one a row
  std::array<float, 4> wall{};       // xy: the middle on the picture; z: the wall's depth; w: pixels a mm
  std::array<float, 4> footprint{};  // the corners seen straight back on the wall (pixels)
  std::array<float, 4> occlusion{};  // x: its strength; y: the floor; z: its reach past the footprint
  std::array<float, 2 * video::layout::CaseOutline::kMostPoints> covered{};  // the case's own outline
  std::array<float, 4> covered_by{};  // x: its points; y: its turn (1, -1); z: how far in shading stops
  std::array<float, 4> source{};      // the visualizer's light: its strip in its picture (0 to 1)
  std::array<float, 4> glow_at{};     // its light on the kept band: its left (pixels), 1 / its width
};
constexpr std::size_t kRow = 16;
static_assert(sizeof(CaseConstants) % kRow == 0 && sizeof(PlaceConstants) % kRow == 0);
// (Row by row as the shader's Place has them: case_shaders.hlsl.)
// NOLINTBEGIN(readability-magic-numbers): the shader's rows, counted
static_assert(offsetof(PlaceConstants, grid) == 9 * kRow && offsetof(PlaceConstants, corners) == 10 * kRow &&
              offsetof(PlaceConstants, wall) == 18 * kRow &&
              offsetof(PlaceConstants, occlusion) == 20 * kRow &&
              offsetof(PlaceConstants, covered_by) == 25 * kRow &&
              offsetof(PlaceConstants, glow_at) == 27 * kRow);
// NOLINTEND(readability-magic-numbers)

// The surface `target` draws into (none: not a surface's bitmap).
ComPtr<IDXGISurface> surface_of(const ID2D1DeviceContext& target) {
  ComPtr<ID2D1Image> image;
  target.GetTarget(image.GetAddressOf());
  ComPtr<ID2D1Bitmap1> bitmap;
  ComPtr<IDXGISurface> surface;
  if (image == nullptr || image.As(&bitmap) < 0 || bitmap->GetSurface(surface.GetAddressOf()) < 0) {
    return nullptr;
  }
  return surface;
}

Box scaled(const Box& box, float scale) noexcept {
  return Box{.left = box.left * scale,
             .top = box.top * scale,
             .right = box.right * scale,
             .bottom = box.bottom * scale};
}

D2D1_RECT_F rect(const Box& box) noexcept {
  return D2D1::RectF(box.left, box.top, box.right, box.bottom);
}

template <typename Constants>
void write(ID3D11DeviceContext& context, ID3D11Buffer& buffer, const Constants& constants) {
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (context.Map(&buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped) >= 0 && mapped.pData != nullptr) {
    *static_cast<Constants*>(mapped.pData) = constants;
    context.Unmap(&buffer, 0);
  }
}

// The corners' steps for a case `side` pixels across.
std::uint32_t steps_for(const video::layout::CaseShape& shape, float side) noexcept {
  const float corner_pixels = shape.corner * side / shape.width;
  const auto quarter = corner_pixels * kQuarterCircle / kSegmentPixels;
  return std::clamp(static_cast<std::uint32_t>(std::ceil(quarter)), kLeastSteps, kMostSteps);
}

// A spine's ground, and the ink on it: the cover's edge stretched across (its colors down the length),
// ink black or white by the worst contrast along it and a band behind the text where even that is
// short (`band`: its opacity); else plain.
struct SpineInk {
  std::uint32_t ink = kSpineText;
  std::uint32_t quiet = kLabelText;
  std::uint32_t band_colour = 0;
  float band = 0.0F;
};

// The case's own constants: its view, the light, its plastic and its tray.
void put_own(CaseConstants& constants, const CaseLook& look, const video::layout::CaseShape& shape,
             const video::layout::CaseMatrices& matrices) {
  constexpr video::layout::Vec3 kToward = video::layout::kTowardLight;
  const float length = std::hypot(kToward.x, kToward.y, kToward.z);
  constants.to_clip = matrices.to_clip;
  constants.to_view = matrices.to_view;
  constants.light = {kToward.x / length, kToward.y / length, kToward.z / length, kAmbient};
  constants.tint = kTint;
  constants.finish = {static_cast<float>(look.gloss) / kPercent, kShininess, shape.rib_pitch,
                      shape.rib_depth};
  constants.blank = {kBlank[0], kBlank[1], kBlank[2], kPaperGrey};
  const bool black = look.tray == video::layout::CaseTray::Black;
  constants.tray = {black ? kBlackTray[0] : kTint[0], black ? kBlackTray[1] : kTint[1],
                    black ? kBlackTray[2] : kTint[2], video::layout::tray_from(shape)};
  constants.tray_seen = {black ? kThroughBlackTray : kThroughClearTray, 0.0F, 0.0F, 0.0F};
}

constexpr float kFarthest = std::numeric_limits<float>::max();

// Where on the tile a neighbor's shadow can fall (pixels): its corners `box` (this case's view, mm),
// and carried away from the light as far back as this case (`own`) reaches, seen; widened by the
// shadow's softest edge. (The sky it hides has no such edge: worked out everywhere.)
Box shadow_reach(const video::layout::CaseFrame& frame, const Box& tile, const video::layout::CaseShadow& own,
                 const std::array<video::layout::Vec3, 8>& box, const video::layout::BoxSilhouette& seen) {
  float deepest = 0.0F;
  for (const video::layout::Vec3& corner : own.box) {
    deepest = std::max(deepest, corner.z + frame.distance);
  }
  const video::layout::Vec3 way{.x = -seen.toward.x, .y = -seen.toward.y, .z = -seen.toward.z};
  Box reach{.left = kFarthest, .top = kFarthest, .right = -kFarthest, .bottom = -kFarthest};
  float nearest = kFarthest;
  float travel = 0.0F;
  const auto add = [&](const video::layout::Vec3& point) {
    const float depth = std::max(point.z, 1.0F);
    nearest = std::min(nearest, depth);
    const float across = frame.eye_x - tile.left + (frame.scale * point.x * frame.distance / depth);
    const float down = frame.eye_y - tile.top + (frame.scale * point.y * frame.distance / depth);
    reach = Box{.left = std::min(reach.left, across),
                .top = std::min(reach.top, down),
                .right = std::max(reach.right, across),
                .bottom = std::max(reach.bottom, down)};
  };
  for (const video::layout::Vec3& corner : box) {
    add(corner);
    if (way.z > 0.0F) {
      const float carried = std::max(0.0F, (deepest - corner.z) / way.z);
      travel = std::max(travel, carried);
      add(video::layout::Vec3{.x = corner.x + (way.x * carried),
                              .y = corner.y + (way.y * carried),
                              .z = corner.z + (way.z * carried)});
    }
  }
  constexpr float kLeastMargin = 2.0F;  // mm: the shadow's edge where the light went least
  const float margin = std::max(kWall.spread * travel, kLeastMargin) * frame.scale * frame.distance / nearest;
  return Box{.left = reach.left - margin,
             .top = reach.top - margin,
             .right = reach.right + margin,
             .bottom = reach.bottom + margin};
}

// Neighbor `which` (`other`'s box, in the view of this case, `own`, at `frame` on `tile`) into the
// constants: where it can shade, its box as the light sees it, its corners and its silhouette.
void put_neighbor(CaseConstants& constants, std::size_t which, const video::layout::CaseFrame& frame,
                  const Box& tile, const video::layout::CaseShadow& own,
                  const video::layout::CaseShadow& other) {
  const std::array<video::layout::Vec3, 8> box = video::layout::neighbor_box(own, other, frame.distance);
  const video::layout::BoxSilhouette seen = video::layout::box_silhouette(box, kWall.toward);
  const Box reach = shadow_reach(frame, tile, own, box, seen);
  constants.near_reach.at(kRowFloats * which) = reach.left;
  constants.near_reach.at((kRowFloats * which) + 1) = reach.top;
  constants.near_reach.at((kRowFloats * which) + 2) = reach.right;
  constants.near_reach.at((kRowFloats * which) + 3) = reach.bottom;
  const std::size_t row = kRowFloats * 4 * which;
  constants.near_box.at(row) = seen.middle.x;
  constants.near_box.at(row + 1) = seen.middle.y;
  constants.near_box.at(row + 2) = seen.middle.z;
  // (How far toward the light it reaches: nearer the light than that, nothing of it shades.)
  float toward_most = -kFarthest;
  for (const video::layout::Vec3& corner : box) {
    toward_most = std::max(
        toward_most, (corner.x * seen.toward.x) + (corner.y * seen.toward.y) + (corner.z * seen.toward.z));
  }
  constants.near_box.at(row + 3) = toward_most;
  for (std::size_t axis = 0; axis < seen.axes.size(); ++axis) {
    const std::size_t at = row + (kRowFloats * (axis + 1));
    constants.near_box.at(at) = seen.axes.at(axis).x;
    constants.near_box.at(at + 1) = seen.axes.at(axis).y;
    constants.near_box.at(at + 2) = seen.axes.at(axis).z;
    constants.near_box.at(at + 3) = seen.half.at(axis);
  }
  for (std::size_t corner = 0; corner < box.size(); ++corner) {
    const std::size_t at = kRowFloats * ((8 * which) + corner);
    constants.near_corners.at(at) = box.at(corner).x;
    constants.near_corners.at(at + 1) = box.at(corner).y;
    constants.near_corners.at(at + 2) = box.at(corner).z;
  }
  for (std::size_t point = 0; point < seen.count; ++point) {
    const std::size_t at = kRowFloats * ((8 * which) + point);
    constants.near_outline.at(at) = seen.points.at(point).x;
    constants.near_outline.at(at + 1) = seen.points.at(point).y;
    constants.near_outline.at(at + 2) = seen.points.at(point).along;
  }
  constants.light_plane = {seen.across.x, seen.across.y, seen.across.z, constants.light_plane[3],
                           seen.down.x,   seen.down.y,   seen.down.z,   constants.light_plane[7]};
  constants.light_plane.at(which == 0 ? 3 : 7) = static_cast<float>(seen.count);
}

// A case drawn over this one, its `outline` (picture pixels), as cover `covers` (how many so far) in
// the tile's pixels; false if it is no outline.
bool put_cover(CaseConstants& constants, std::size_t covers, const Box& tile,
               const video::layout::CaseOutline& outline) {
  if (outline.count < 3) {
    return false;
  }
  for (std::size_t at = 0; at < outline.count; ++at) {
    const video::layout::CaseOutline::Point& here = outline.points.at(at);
    constants.over_outline.at((16 * covers) + (2 * at)) = here.x - tile.left;
    constants.over_outline.at((16 * covers) + (2 * at) + 1) = here.y - tile.top;
  }
  constants.over_by.at(covers) = static_cast<float>(outline.count);
  return true;
}

SpineInk spine_ground(ID2D1DeviceContext& target, const D2D1_RECT_F& place,
                      std::span<const std::uint32_t> strip, ID2D1SolidColorBrush& brush) {
  constexpr std::uint32_t kInkWhite = 0xF2F2F0;
  constexpr std::uint32_t kInkBlack = 0x16171C;
  constexpr std::uint32_t kOpaque = 0xFF000000U;
  std::array<std::uint32_t, video::layout::SpineArt::kSteps> pixels{};
  for (std::size_t at = 0; at < pixels.size() && at < strip.size(); ++at) {
    pixels.at(at) = kOpaque | strip[at];
  }
  ComPtr<ID2D1Bitmap> ground;
  if (strip.empty() || target.CreateBitmap(D2D1::SizeU(1, static_cast<UINT32>(pixels.size())), pixels.data(),
                                           sizeof(std::uint32_t),
                                           D2D1::BitmapProperties(D2D1::PixelFormat(
                                               DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                           &ground) < 0) {
    brush.SetColor(D2D1::ColorF(kSpineColour));
    target.FillRectangle(place, &brush);
    return SpineInk{};
  }
  target.DrawBitmap(ground.Get(), &place, 1.0F, D2D1_INTERPOLATION_MODE_LINEAR, nullptr, nullptr);
  const bool black = video::layout::spine_ink_black(strip);
  const std::uint32_t ink = black ? kInkBlack : kInkWhite;
  const std::uint32_t under = black ? kInkWhite : kInkBlack;
  return SpineInk{.ink = ink,
                  .quiet = ink,
                  .band_colour = under,
                  .band = video::layout::spine_scrim(strip, ink, under, video::layout::kReadableLarge)};
}

}  // namespace

CaseStyle::CaseStyle(ID3D11Device& device, const CaseLook& look, const video::layout::BandGeometry& geometry,
                     float scale, bool fill, const CoverLay& lay)
    : look_(look), slots_(geometry.slots), fill_(fill), device_(&device), flat_(lay) {
  place(geometry, scale, lay);
  if (!ready_pipeline()) {
    broken_ = true;
  }
}

void CaseStyle::retune(ID2D1DeviceContext& target, const CaseLook& look,
                       const video::layout::BandGeometry& geometry, float scale, bool fill,
                       const CoverLay& lay) {
  const CaseLook was = look_;
  const float grid_was = grid_side_;
  const float current_was = current_spot_.slot.width();
  look_ = look;
  slots_ = geometry.slots;
  fill_ = fill;
  flat_.relay(lay);
  place(geometry, scale, lay);
  // The tiles worked out again as the cases are next drawn; the meshes made again for another
  // thickness (a new size of slot makes its own: make_mesh); the room found again; the band drawn whole.
  const bool thicker = look.thickness != was.thickness;
  for (Form& form : forms_) {
    form.placed = false;
    if (thicker) {
      form.grid_mesh = Mesh{};
      form.current_mesh = Mesh{};
    }
  }
  room_found_ = false;
  let_go_kept();
  if (broken_) {
    return;
  }
  // The inlays drawn for another case or slot, or spines that read or look otherwise, drawn again.
  constexpr float kSameSide = 0.01F;  // pixels
  const auto resized = [](float one, float other) { return std::abs(one - other) > kSameSide; };
  const bool spines = look.spine_reads != was.spine_reads || look.spine_ground != was.spine_ground;
  if (thicker || spines || resized(grid_side_, grid_was)) {
    for (Kept& kept : kept_) {
      if (kept.key != 0 && kept.text != nullptr) {
        kept.textures.inlay =
            inlay_texture(target, *kept.text, forms_.at(kept.form).shape, grid_side_, kept.art);
      }
    }
  }
  if (!fill_ && current_text_key_ != 0 &&
      (current_.inlay == nullptr || thicker || spines || resized(current_spot_.slot.width(), current_was))) {
    current_.inlay = inlay_texture(target, current_text_, forms_.at(current_form_).shape,
                                   current_spot_.slot.width(), current_art_);
  }
}

void CaseStyle::place(const video::layout::BandGeometry& geometry, float scale, const CoverLay& lay) {
  reach_ = video::layout::motion_reach(look_.liveliness);
  stack_ = video::layout::stack_look(lay.overlap, lay.scatter, lay.askew, lay.perspective);
  // Each thickness's measures: the setting's, and a step more for each pair of discs past two.
  for (std::uint32_t steps = 0; steps < forms_.size(); ++steps) {
    forms_.at(steps).shape.thickness =
        static_cast<float>(video::layout::case_thickness(look_.thickness, steps)) / kTenths;
  }
  const float tilt = static_cast<float>(look_.tilt) * video::layout::kRadiansPerDegree;
  // (A case's frame asks only its width: the same for every thickness.)
  const video::layout::CaseShape& shape = forms_.front().shape;
  // (All of them seen from one camera, in front of the picture's middle: the band from above; the
  // sides' cases seen standing on their slots' bottom edges, the current one where it was.)
  const video::layout::CaseEye eye = video::layout::picture_eye(scale);
  const auto spot_for = [&shape, &eye](const Box& slot, const CasePose& rest) {
    return Spot{.frame = video::layout::standing_frame(shape, slot, eye, rest), .slot = slot, .rest = rest};
  };
  // The stack: turned further as the cases overlap (their spines side by side at the most), each
  // askew its own way; scattered, a case moves as far as its tile allows.
  const float turn = video::layout::stack_turn(tilt, stack_.overlap);
  video::layout::StackLook askew_only = stack_;
  askew_only.scatter = 0.0F;
  scatter_reach_ = video::layout::CasePose{.roll = stack_.scatter * video::layout::kScatterRoll};
  for (std::uint32_t at = 0; at < std::min(slots_, video::layout::kMostSlots); ++at) {
    const float roll = video::layout::stack_pose(askew_only, at, geometry.rows, 0).roll;
    CasePose before = video::layout::rest_pose(turn, false);
    CasePose after = video::layout::rest_pose(turn, true);
    before.roll = roll;
    after.roll = -roll;  // (mirrored: the two sides lean as a pair)
    history_spots_.at(at) = spot_for(scaled(geometry.history.at(at), scale), before);
    next_spots_.at(at) = spot_for(scaled(geometry.next.at(at), scale), after);
  }
  grid_side_ = geometry.cell * scale;
  grid_pitch_ = geometry.cell > 0.0F ? geometry.pitch / geometry.cell * shape.width : 0.0F;
  eye_ = eye;
  tilt_ = tilt;
  rows_ = std::max<std::uint32_t>(geometry.rows, 1);
  shelf_ = lay.overlap >= video::layout::kShelfOverlap;
  moved_found_ = false;
  scale_ = scale;
  const Box current = scaled(geometry.cover, scale);
  current_spot_ = Spot{.frame = video::layout::case_frame(shape, current, eye),
                       .slot = current,
                       .rest = video::layout::rest_pose(tilt, false)};
  // (Moving until the first picture's cases find how much room they have.)
  moves_ = look_.liveliness != video::layout::Liveliness::Off;
}

void CaseStyle::make_room(std::span<const std::uint64_t> history, std::span<const std::uint64_t> next,
                          bool current) {
  if (look_.liveliness == video::layout::Liveliness::Off) {
    return;  // (every share none: nothing moves)
  }
  // This picture's cases: their releases and thicknesses; the same as last time, the same room.
  const RoomFor wanted = cases_for(history, next, current);
  const std::size_t count = history.size() + next.size() + (current ? 1 : 0);
  if (room_found_ && wanted == room_for_) {
    return;
  }
  room_for_ = wanted;
  room_found_ = true;
  const float stacked = video::layout::stack_motion(stack_.overlap);
  std::array<video::layout::RoomCase, kMostDrawn> cases{};
  const auto place = [&](std::size_t at, const Spot& spot, float share) {
    cases.at(at) =
        video::layout::RoomCase{.centre_x = spot.frame.centre_x,
                                .centre_y = spot.frame.centre_y,
                                .scale = spot.frame.scale,
                                .size = video::layout::case_size(forms_.at(wanted.forms.at(at)).shape),
                                .rest = spot.rest,
                                .reach = video::layout::share_of(reach_, share)};
  };
  for (std::size_t at = 0; at < history.size(); ++at) {
    place(at, scattered(side_spot(history_moved_.at(at), history_spots_.at(at)), at, history[at]), stacked);
  }
  for (std::size_t at = 0; at < next.size(); ++at) {
    place(history.size() + at, scattered(side_spot(next_moved_.at(at), next_spots_.at(at)), at, next[at]),
          stacked);
  }
  if (current) {
    place(count - 1, current_spot_, 1.0F);
  }
  std::array<float, kMostDrawn> room{};
  video::layout::motion_room(std::span(cases).first(count), std::span(room).first(count));
  const auto kept = [](float share) { return share < video::layout::kLeastRoom ? 0.0F : share; };
  moves_ = false;
  for (std::size_t at = 0; at < history.size(); ++at) {
    history_share_.at(at) = kept(stacked * room.at(at));
    moves_ = moves_ || history_share_.at(at) > 0.0F;
  }
  for (std::size_t at = 0; at < next.size(); ++at) {
    next_share_.at(at) = kept(stacked * room.at(history.size() + at));
    moves_ = moves_ || next_share_.at(at) > 0.0F;
  }
  current_share_ = current ? room.at(count - 1) : 0.0F;
  moves_ = moves_ || current_share_ > 0.0F;
}

CaseStyle::RoomFor CaseStyle::cases_for(std::span<const std::uint64_t> history,
                                        std::span<const std::uint64_t> next, bool current) noexcept {
  RoomFor wanted;
  wanted.history = history.size();
  wanted.next = next.size();
  wanted.current = current;
  std::size_t count = 0;
  for (const std::span<const std::uint64_t> side : {history, next}) {
    for (const std::uint64_t key : side) {
      wanted.keys.at(count) = key;
      wanted.facing.at(count) = facing_of(key);
      wanted.forms.at(count++) = form_of(key);
    }
  }
  if (current) {
    wanted.forms.at(count) = current_form_;
  }
  return wanted;
}

void CaseStyle::move_along(std::span<const std::uint64_t> history, std::span<const std::uint64_t> next) {
  const RoomFor wanted = cases_for(history, next, false);
  if (moved_found_ && wanted == moved_for_) {
    return;
  }
  moved_for_ = wanted;
  moved_found_ = true;
  move_side(history, history_spots_, -1.0F, history_moved_);
  move_side(next, next_spots_, 1.0F, next_moved_);
}

void CaseStyle::move_side(std::span<const std::uint64_t> side, std::span<const Spot> spots, float outward,
                          std::span<Moved> moved) {
  std::ranges::fill(moved, Moved{});
  const std::size_t count = std::min({side.size(), spots.size(), moved.size()});
  if (count == 0) {
    return;
  }
  // Each row on its own, from the middle outward (a slot's row: its place's remainder by the rows).
  const video::layout::CaseShape& usual = forms_.front().shape;
  const video::layout::RowGrid grid{
      .width = usual.width,
      .pitch = grid_pitch_,
      .usual = video::layout::RowCase{.thickness = usual.thickness, .turn = spots.front().rest.turn},
      .shelf = shelf_};
  constexpr float kLeastMove = 0.01F;  // pixels
  // (Facing out: turned as Tilt turns the facing grid's cases, leaning as its slot's.)
  const float facing_turn = video::layout::rest_pose(tilt_, outward > 0.0F).turn;
  for (std::size_t row = 0; row < rows_; ++row) {
    std::array<video::layout::RowCase, video::layout::kMostColumns> cases{};
    std::array<std::uint32_t, video::layout::kMostColumns> forms{};
    std::array<bool, video::layout::kMostColumns> facing{};
    std::array<float, video::layout::kMostColumns> offsets{};
    std::size_t in_row = 0;
    for (std::size_t at = row; at < count && in_row < cases.size(); at += rows_, ++in_row) {
      const std::uint32_t form = form_of(side[at]);
      forms.at(in_row) = form;
      facing.at(in_row) = facing_of(side[at]);
      cases.at(in_row) =
          video::layout::RowCase{.thickness = forms_.at(form).shape.thickness,
                                 .turn = facing.at(in_row) ? facing_turn : spots[at].rest.turn};
    }
    video::layout::row_offsets(std::span(cases).first(in_row), grid, offsets);
    for (std::size_t at = row, column = 0; column < in_row; at += rows_, ++column) {
      const float by = offsets.at(column) * spots[at].frame.scale;
      if (by < kLeastMove && !facing.at(column)) {
        continue;
      }
      Moved& one = moved[at];
      const video::layout::CaseShape& shape = forms_.at(forms.at(column)).shape;
      one.moved = true;
      one.by = by;
      one.spot = spots[at];
      one.spot.frame.centre_x += outward * by;
      one.spot.slot.left += outward * by;
      one.spot.slot.right += outward * by;
      if (facing.at(column)) {  // (seen otherwise: standing on its slot's bottom edge again)
        one.spot.rest.turn = facing_turn;
        one.spot.frame = video::layout::standing_frame(shape, one.spot.slot, eye_, one.spot.rest);
      }
      one.tile = grid_tile(shape, one.spot);
      one.shade = shade_reach(shape, one.spot, grid_reach());
    }
  }
}

bool CaseStyle::facing_of(std::uint64_t key) noexcept {
  if (!shelf_ || look_.face_out == video::layout::FaceOut::Never) {
    return false;
  }
  const Kept* kept = find(key);
  return kept != nullptr && kept->text != nullptr &&
         video::layout::faces_out(look_.face_out, key, kept->text->face_out);
}

video::layout::CasePose CaseStyle::grid_reach() const noexcept {
  const CasePose stacked = video::layout::share_of(reach_, video::layout::stack_motion(stack_.overlap));
  return CasePose{.turn = stacked.turn + scatter_reach_.turn,
                  .tip = stacked.tip + scatter_reach_.tip,
                  .roll = stacked.roll + scatter_reach_.roll};
}

Box CaseStyle::grid_tile(const video::layout::CaseShape& shape, const Spot& spot) const noexcept {
  return widened(video::layout::case_tile(shape, spot.frame, spot.rest, grid_reach()), spot.slot.width());
}

CaseStyle::Spot CaseStyle::scattered(const Spot& spot, std::size_t at, std::uint64_t key) const noexcept {
  if (stack_.scatter <= 0.0F) {
    return spot;
  }
  video::layout::StackLook scatter_only = stack_;
  scatter_only.askew = 0.0F;
  const video::layout::StackPose pose =
      video::layout::stack_pose(scatter_only, static_cast<std::uint32_t>(at), 1, key);
  Spot moved = spot;
  moved.frame.centre_x += pose.across * spot.slot.width();
  moved.frame.centre_y += pose.down * spot.slot.width();
  moved.rest.roll += pose.roll;
  return moved;
}

video::layout::Box CaseStyle::shade_reach(const video::layout::CaseShape& shape, const Spot& spot,
                                          const video::layout::CasePose& reach) noexcept {
  return video::layout::case_shadow_tile(shape, spot.frame, spot.rest, reach, kWall,
                                         kWall.spread * kShadowReach);
}

video::layout::Box CaseStyle::widened(const video::layout::Box& tile, float side) const noexcept {
  const float across = std::ceil(stack_.scatter * video::layout::kScatterAcross * side);
  const float down = std::ceil(stack_.scatter * video::layout::kScatterDown * side);
  return video::layout::Box{.left = tile.left - across,
                            .top = tile.top - down,
                            .right = tile.right + across,
                            .bottom = tile.bottom + down};
}

bool CaseStyle::moving() const noexcept {
  return !broken_ && moves_;
}

std::uint32_t CaseStyle::finest_shadow_scale() const noexcept {
  // The smallest case's shadow's edges that show - its front's, carried furthest: a gap and a case's
  // thickness (where its light went least, at the back's corners, it is sharper, but mostly under the
  // case: buffers 2 and 4 times coarser differ from the finest by 2 and 4 levels, on a few pixels,
  // 2026-12-18) - fade over their softness on each side of the edge.
  constexpr float kFadeSides = 2.0F;
  const float away = -kWall.toward.z / std::hypot(kWall.toward.x, kWall.toward.y, kWall.toward.z);
  const float side = slots_ > 0 ? grid_side_ : current_spot_.slot.width();
  const float pixels_a_millimetre = side / video::layout::standard_case::kWidth;
  const float least =
      kWall.spread * ((kWall.gap + video::layout::standard_case::kThickness) / away) * pixels_a_millimetre;
  return video::layout::ShadowScale::finest_for(kFadeSides * least);
}

bool CaseStyle::moving_over(const Box& pixels) const noexcept {
  if (!moving()) {
    return false;
  }
  // Any tile a case may be drawn in (it holds the case in every pose), or where its shadow may fall.
  const auto over = [&pixels](const Box& box) {
    return !box.empty() && box.left < pixels.right && pixels.left < box.right && box.top < pixels.bottom &&
           pixels.top < box.bottom;
  };
  const std::uint32_t slots = std::min(slots_, video::layout::kMostSlots);
  const auto moved_over = [&over](const Moved& moved) {
    return moved.moved && (over(moved.tile) || over(moved.shade));
  };
  if (std::ranges::any_of(std::span(history_moved_).first(slots), moved_over) ||
      std::ranges::any_of(std::span(next_moved_).first(slots), moved_over)) {
    return true;
  }
  return std::ranges::any_of(forms_, [&](const Form& form) {
    return form.placed && (std::ranges::any_of(std::span(form.history_tiles).first(slots), over) ||
                           std::ranges::any_of(std::span(form.history_shades).first(slots), over) ||
                           std::ranges::any_of(std::span(form.next_tiles).first(slots), over) ||
                           std::ranges::any_of(std::span(form.next_shades).first(slots), over) ||
                           (!fill_ && (over(form.current_tile) || over(form.current_shade))));
  });
}

bool CaseStyle::ready_pipeline() {
  ComPtr<ID3D11DeviceContext> context;
  device_->GetImmediateContext(context.GetAddressOf());
  ComPtr<ID3D11Device1> device1;
  if (context.As(&context_) < 0 || device_.As(&device1) < 0 || device_.As(&lock_) < 0) {
    return false;
  }
  const D3D_FEATURE_LEVEL level = device_->GetFeatureLevel();
  D3D_FEATURE_LEVEL chosen = level;
  if (device1->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION, IID_ID3D11Device1, &chosen,
                                        state_.GetAddressOf()) < 0) {
    return false;
  }
  const std::span<const BYTE> case_vertex(kCaseVertexShader);
  const std::array<D3D11_INPUT_ELEMENT_DESC, 4> inputs{
      D3D11_INPUT_ELEMENT_DESC{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA,
                               0},
      D3D11_INPUT_ELEMENT_DESC{"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, D3D11_APPEND_ALIGNED_ELEMENT,
                               D3D11_INPUT_PER_VERTEX_DATA, 0},
      D3D11_INPUT_ELEMENT_DESC{"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, D3D11_APPEND_ALIGNED_ELEMENT,
                               D3D11_INPUT_PER_VERTEX_DATA, 0},
      D3D11_INPUT_ELEMENT_DESC{"SURFACE", 0, DXGI_FORMAT_R8_UINT, 0, D3D11_APPEND_ALIGNED_ELEMENT,
                               D3D11_INPUT_PER_VERTEX_DATA, 0}};
  constexpr std::size_t kVertexBytes = 36;  // (the layout above, and the surface's byte padded)
  static_assert(sizeof(video::layout::CaseVertex) == kVertexBytes);
  const auto pixel = [this](std::span<const BYTE> code, ComPtr<ID3D11PixelShader>& out) {
    return device_->CreatePixelShader(code.data(), code.size(), nullptr, out.GetAddressOf()) >= 0;
  };
  const std::span<const BYTE> place_vertex(kPlaceShader);
  const std::span<const BYTE> cover_vertex(kCoverShader);
  if (device_->CreateVertexShader(case_vertex.data(), case_vertex.size(), nullptr,
                                  case_vertex_.GetAddressOf()) < 0 ||
      device_->CreateVertexShader(place_vertex.data(), place_vertex.size(), nullptr,
                                  place_vertex_.GetAddressOf()) < 0 ||
      device_->CreateVertexShader(cover_vertex.data(), cover_vertex.size(), nullptr,
                                  cover_vertex_.GetAddressOf()) < 0 ||
      !pixel(kCasePixelShader, case_pixel_) || !pixel(kLidShader, lid_pixel_) ||
      !pixel(kShadowShader, shadow_pixel_) || !pixel(kShadesShader, shades_pixel_) ||
      !pixel(kGlowShader, glow_pixel_) || !pixel(kNearShader, near_pixel_) ||
      !pixel(kLitShader, lit_pixel_) ||
      device_->CreateInputLayout(inputs.data(), static_cast<UINT>(inputs.size()), case_vertex.data(),
                                 case_vertex.size(), input_.GetAddressOf()) < 0) {
    return false;
  }
  // Several samples a pixel where the card has them for the picture's format (smooth edges).
  UINT levels = 0;
  samples_ =
      device_->CheckMultisampleQualityLevels(DXGI_FORMAT_B8G8R8A8_UNORM, kSamples, &levels) >= 0 && levels > 0
          ? kSamples
          : 1;
  if (!pixel(samples_ == kSamples ? std::span<const BYTE>(kTile4Shader) : std::span<const BYTE>(kTile1Shader),
             tile_pixel_)) {
    return false;
  }
  const D3D11_RASTERIZER_DESC solid{.FillMode = D3D11_FILL_SOLID,
                                    .CullMode = D3D11_CULL_BACK,
                                    // (jewel_case.h winds outward faces so, as the screen shows them)
                                    .FrontCounterClockwise = TRUE,
                                    .DepthBias = 0,
                                    .DepthBiasClamp = 0.0F,
                                    .SlopeScaledDepthBias = 0.0F,
                                    .DepthClipEnable = TRUE,
                                    .ScissorEnable = FALSE,
                                    .MultisampleEnable = samples_ > 1 ? TRUE : FALSE,
                                    .AntialiasedLineEnable = FALSE};
  D3D11_RASTERIZER_DESC flat = solid;
  flat.CullMode = D3D11_CULL_NONE;
  flat.MultisampleEnable = FALSE;
  constexpr D3D11_DEPTH_STENCILOP_DESC kKeep{.StencilFailOp = D3D11_STENCIL_OP_KEEP,
                                             .StencilDepthFailOp = D3D11_STENCIL_OP_KEEP,
                                             .StencilPassOp = D3D11_STENCIL_OP_KEEP,
                                             .StencilFunc = D3D11_COMPARISON_ALWAYS};
  const D3D11_DEPTH_STENCIL_DESC depth{.DepthEnable = TRUE,
                                       .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL,
                                       .DepthFunc = D3D11_COMPARISON_LESS,
                                       .StencilEnable = FALSE,
                                       .StencilReadMask = D3D11_DEFAULT_STENCIL_READ_MASK,
                                       .StencilWriteMask = D3D11_DEFAULT_STENCIL_WRITE_MASK,
                                       .FrontFace = kKeep,
                                       .BackFace = kKeep};
  D3D11_DEPTH_STENCIL_DESC tested = depth;
  tested.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
  tested.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
  D3D11_DEPTH_STENCIL_DESC none = depth;
  none.DepthEnable = FALSE;
  constexpr D3D11_RENDER_TARGET_BLEND_DESC kOver{.BlendEnable = TRUE,
                                                 .SrcBlend = D3D11_BLEND_ONE,
                                                 .DestBlend = D3D11_BLEND_INV_SRC_ALPHA,
                                                 .BlendOp = D3D11_BLEND_OP_ADD,
                                                 .SrcBlendAlpha = D3D11_BLEND_ONE,
                                                 .DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA,
                                                 .BlendOpAlpha = D3D11_BLEND_OP_ADD,
                                                 .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL};
  const D3D11_BLEND_DESC over{.AlphaToCoverageEnable = FALSE,
                              .IndependentBlendEnable = FALSE,
                              .RenderTarget = {kOver, kOver, kOver, kOver, kOver, kOver, kOver, kOver}};
  // The shadows gathered in one channel: each over those before (a + b - ab), as they were over the
  // picture.
  constexpr D3D11_RENDER_TARGET_BLEND_DESC kGather{.BlendEnable = TRUE,
                                                   .SrcBlend = D3D11_BLEND_ONE,
                                                   .DestBlend = D3D11_BLEND_INV_SRC_COLOR,
                                                   .BlendOp = D3D11_BLEND_OP_ADD,
                                                   .SrcBlendAlpha = D3D11_BLEND_ONE,
                                                   .DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA,
                                                   .BlendOpAlpha = D3D11_BLEND_OP_ADD,
                                                   .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED};
  const D3D11_BLEND_DESC gather{
      .AlphaToCoverageEnable = FALSE,
      .IndependentBlendEnable = FALSE,
      .RenderTarget = {kGather, kGather, kGather, kGather, kGather, kGather, kGather, kGather}};
  const D3D11_SAMPLER_DESC even{.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
                                .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
                                .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
                                .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
                                .MipLODBias = 0.0F,
                                .MaxAnisotropy = 1,
                                .ComparisonFunc = D3D11_COMPARISON_NEVER,
                                .BorderColor = {0.0F, 0.0F, 0.0F, 0.0F},
                                .MinLOD = 0.0F,
                                .MaxLOD = D3D11_FLOAT32_MAX};
  const D3D11_SAMPLER_DESC sampler{.Filter = D3D11_FILTER_ANISOTROPIC,
                                   .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
                                   .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
                                   .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
                                   .MipLODBias = 0.0F,
                                   .MaxAnisotropy = 4,
                                   .ComparisonFunc = D3D11_COMPARISON_NEVER,
                                   .BorderColor = {0.0F, 0.0F, 0.0F, 0.0F},
                                   .MinLOD = 0.0F,
                                   .MaxLOD = D3D11_FLOAT32_MAX};
  const auto constants = [this](UINT size, ComPtr<ID3D11Buffer>& out) {
    D3D11_BUFFER_DESC description{};
    description.ByteWidth = size;
    description.Usage = D3D11_USAGE_DYNAMIC;
    description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    return device_->CreateBuffer(&description, nullptr, out.GetAddressOf()) >= 0;
  };
  return device_->CreateRasterizerState(&solid, solid_.GetAddressOf()) >= 0 &&
         device_->CreateRasterizerState(&flat, plain_.GetAddressOf()) >= 0 &&
         device_->CreateDepthStencilState(&depth, depth_.GetAddressOf()) >= 0 &&
         device_->CreateDepthStencilState(&tested, depth_test_.GetAddressOf()) >= 0 &&
         device_->CreateDepthStencilState(&none, no_depth_.GetAddressOf()) >= 0 &&
         device_->CreateBlendState(&over, over_.GetAddressOf()) >= 0 &&
         device_->CreateBlendState(&gather, gather_.GetAddressOf()) >= 0 &&
         device_->CreateSamplerState(&sampler, sampler_.GetAddressOf()) >= 0 &&
         device_->CreateSamplerState(&even, even_.GetAddressOf()) >= 0 &&
         constants(sizeof(CaseConstants), case_constants_) &&
         constants(sizeof(PlaceConstants), place_constants_);
}

bool CaseStyle::make_mesh(const video::layout::CaseShape& shape, Mesh& mesh, float side) {
  video::layout::CaseShape stepped = shape;
  stepped.corner_steps = steps_for(shape, side);
  if (mesh.vertices != nullptr && mesh.corner_steps == stepped.corner_steps) {
    return true;
  }
  video::layout::CaseMesh made;
  video::layout::build_case(stepped, made);
  D3D11_BUFFER_DESC description{};
  description.Usage = D3D11_USAGE_IMMUTABLE;
  description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  description.ByteWidth = static_cast<UINT>(made.vertices.size() * sizeof(video::layout::CaseVertex));
  D3D11_SUBRESOURCE_DATA data{};
  data.pSysMem = made.vertices.data();
  mesh = Mesh{};
  if (device_->CreateBuffer(&description, &data, mesh.vertices.GetAddressOf()) < 0) {
    return false;
  }
  description.BindFlags = D3D11_BIND_INDEX_BUFFER;
  description.ByteWidth = static_cast<UINT>(made.indices.size() * sizeof(std::uint16_t));
  data.pSysMem = made.indices.data();
  if (device_->CreateBuffer(&description, &data, mesh.indices.GetAddressOf()) < 0) {
    mesh = Mesh{};
    return false;
  }
  mesh.lid_first = made.lid_first;
  mesh.count = static_cast<std::uint32_t>(made.indices.size());
  mesh.corner_steps = stepped.corner_steps;
  return true;
}

// The picture's texture (Direct2D's target): a view of it to draw into.
bool CaseStyle::ready_target(ID2D1DeviceContext& target) {
  ComPtr<IDXGISurface> surface = surface_of(target);
  if (surface == nullptr) {
    return false;
  }
  if (surface == output_surface_ && output_ != nullptr) {
    return true;
  }
  let_go_kept();
  ComPtr<ID3D11Texture2D> texture;
  if (surface.As(&texture) < 0 ||
      device_->CreateRenderTargetView(texture.Get(), nullptr, output_.ReleaseAndGetAddressOf()) < 0) {
    return false;
  }
  D3D11_TEXTURE2D_DESC described{};
  texture->GetDesc(&described);
  output_width_ = static_cast<float>(described.Width);
  output_height_ = static_cast<float>(described.Height);
  output_surface_ = std::move(surface);
  return true;
}

// The cases of one thickness: each slot's tile worked out (once), the meshes made (again after
// they were let go). None for the current while its cover fills the middle (drawn flat).
bool CaseStyle::ready_form(Form& form) {
  if (!form.placed) {
    for (std::uint32_t at = 0; at < std::min(slots_, video::layout::kMostSlots); ++at) {
      const Spot& before = history_spots_.at(at);
      const Spot& after = next_spots_.at(at);
      // (A slot's tile holds its case as far as the stack lets it move, and its scatter.)
      const CasePose reach = grid_reach();
      form.history_tiles.at(at) = grid_tile(form.shape, before);
      form.next_tiles.at(at) = grid_tile(form.shape, after);
      form.history_shades.at(at) = shade_reach(form.shape, before, reach);
      form.next_shades.at(at) = shade_reach(form.shape, after, reach);
    }
    if (!fill_) {
      form.current_tile =
          video::layout::case_tile(form.shape, current_spot_.frame, current_spot_.rest, reach_);
      form.current_shade = shade_reach(form.shape, current_spot_, reach_);
    }
    form.placed = true;
  }
  return (slots_ == 0 || make_mesh(form.shape, form.grid_mesh, grid_side_)) &&
         (fill_ || make_mesh(form.shape, form.current_mesh, current_spot_.slot.width()));
}

// The tile: as large as the largest case of the thicknesses shown needs - made again larger when
// a thicker case comes, never smaller while the target lasts.
bool CaseStyle::ready_tile(std::span<const bool> shown) {
  float widest = 0.0F;
  float tallest = 0.0F;
  const auto hold = [&widest, &tallest](const Box& tile) {
    widest = std::max(widest, tile.width());
    tallest = std::max(tallest, tile.height());
  };
  const std::uint32_t slots = std::min(slots_, video::layout::kMostSlots);
  for (std::size_t at = 0; at < forms_.size() && at < shown.size(); ++at) {
    const Form& form = forms_.at(at);
    if (!shown[at] || !form.placed) {
      continue;
    }
    std::ranges::for_each(std::span(form.history_tiles).first(slots), hold);
    std::ranges::for_each(std::span(form.next_tiles).first(slots), hold);
    if (!fill_) {
      hold(form.current_tile);
    }
  }
  for (const std::span<const Moved> side :
       {std::span<const Moved>(history_moved_), std::span<const Moved>(next_moved_)}) {
    for (const Moved& moved : side.first(slots)) {
      if (moved.moved) {
        hold(moved.tile);
      }
    }
  }
  const UINT width = std::max<UINT>(static_cast<UINT>(widest), 1);
  const UINT height = std::max<UINT>(static_cast<UINT>(tallest), 1);
  if (tile_target_ != nullptr && width <= tile_width_ && height <= tile_height_) {
    return true;
  }
  near_target_.Reset();
  near_view_.Reset();
  near_depth_.Reset();
  D3D11_TEXTURE2D_DESC tile{};
  tile.Width = std::max(width, tile_width_);
  tile.Height = std::max(height, tile_height_);
  tile.MipLevels = 1;
  tile.ArraySize = 1;
  tile.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  tile.SampleDesc.Count = samples_;
  tile.Usage = D3D11_USAGE_DEFAULT;
  tile.BindFlags =
      static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
  D3D11_TEXTURE2D_DESC depth = tile;
  depth.Format = DXGI_FORMAT_D16_UNORM;
  depth.BindFlags = D3D11_BIND_DEPTH_STENCIL;
  ComPtr<ID3D11Texture2D> colour;
  ComPtr<ID3D11Texture2D> depths;
  if (device_->CreateTexture2D(&tile, nullptr, colour.GetAddressOf()) < 0 ||
      device_->CreateTexture2D(&depth, nullptr, depths.GetAddressOf()) < 0 ||
      device_->CreateRenderTargetView(colour.Get(), nullptr, tile_target_.ReleaseAndGetAddressOf()) < 0 ||
      device_->CreateShaderResourceView(colour.Get(), nullptr, tile_view_.ReleaseAndGetAddressOf()) < 0 ||
      device_->CreateDepthStencilView(depths.Get(), nullptr, tile_depth_.ReleaseAndGetAddressOf()) < 0) {
    tile_target_.Reset();
    tile_width_ = 0;
    tile_height_ = 0;
    return false;
  }
  tile_width_ = tile.Width;
  tile_height_ = tile.Height;
  // The neighbors' light and sky at half its size, one sample a pixel (none: worked out in the tile).
  D3D11_TEXTURE2D_DESC half = tile;
  half.Width = (tile.Width + 1) / 2;
  half.Height = (tile.Height + 1) / 2;
  half.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  half.SampleDesc.Count = 1;
  D3D11_TEXTURE2D_DESC half_depth = half;
  half_depth.Format = DXGI_FORMAT_D16_UNORM;
  half_depth.BindFlags = D3D11_BIND_DEPTH_STENCIL;
  ComPtr<ID3D11Texture2D> lights;
  ComPtr<ID3D11Texture2D> near_depths;
  near_width_ = half.Width;
  near_height_ = half.Height;
  if (device_->CreateTexture2D(&half, nullptr, lights.GetAddressOf()) < 0 ||
      device_->CreateTexture2D(&half_depth, nullptr, near_depths.GetAddressOf()) < 0 ||
      device_->CreateRenderTargetView(lights.Get(), nullptr, near_target_.GetAddressOf()) < 0 ||
      device_->CreateShaderResourceView(lights.Get(), nullptr, near_view_.GetAddressOf()) < 0 ||
      device_->CreateDepthStencilView(near_depths.Get(), nullptr, near_depth_.GetAddressOf()) < 0) {
    near_target_.Reset();
    near_view_.Reset();
    near_depth_.Reset();
  }
  return true;
}

void CaseStyle::forget_target() noexcept {
  for (Kept& kept : kept_) {
    kept = Kept{};
  }
  current_ = Textures{};
  current_text_key_ = 0;
  let_go_kept();
  output_.Reset();
  output_surface_.Reset();
  tile_target_.Reset();
  tile_view_.Reset();
  tile_depth_.Reset();
  near_target_.Reset();
  near_view_.Reset();
  near_depth_.Reset();
  tile_width_ = 0;
  tile_height_ = 0;
  shades_target_.Reset();
  shades_view_.Reset();
  shades_width_ = 0;
  shades_height_ = 0;
  shades_scale_ = 0;
  for (Form& form : forms_) {
    form.grid_mesh = Mesh{};
    form.current_mesh = Mesh{};
  }
  flat_.forget_target();
}

CaseStyle::Kept* CaseStyle::find(std::uint64_t key) noexcept {
  if (key == 0) {
    return nullptr;
  }
  const auto found = std::ranges::find(kept_, key, &Kept::key);
  return found != kept_.end() ? &*found : nullptr;
}

std::uint32_t CaseStyle::form_of(std::uint64_t key) noexcept {
  const Kept* kept = find(key);
  return kept != nullptr ? kept->form : 0;
}

// A cover's pixels as a texture with its smaller sizes (a turned case shows it smaller).
ComPtr<ID3D11ShaderResourceView> CaseStyle::cover_texture(const CoverPixels& cover) {
  constexpr UINT kBytesPerPixel = 4;
  ComPtr<ID3D11ShaderResourceView> made;
  if (cover.pixels.empty() || cover.width == 0 || cover.height == 0 || broken_) {
    return made;
  }
  D3D11_TEXTURE2D_DESC description{};
  description.Width = cover.width;
  description.Height = cover.height;
  description.MipLevels = 0;  // all of them
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags =
      static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
  description.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
  ComPtr<ID3D11Texture2D> texture;
  if (device_->CreateTexture2D(&description, nullptr, texture.GetAddressOf()) < 0 ||
      device_->CreateShaderResourceView(texture.Get(), nullptr, made.GetAddressOf()) < 0) {
    return nullptr;
  }
  context_->UpdateSubresource(texture.Get(), 0, nullptr, cover.pixels.data(), cover.width * kBytesPerPixel,
                              0);
  context_->GenerateMips(made.Get());
  return made;
}

bool CaseStyle::ready_text() {
  if (spine_format_ != nullptr) {
    return true;
  }
  // IDWriteFactory's identifier. Its header offers it only through a compiler extension.
  constexpr GUID kTextFactoryId = {
      0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};
  ComPtr<IUnknown> made;
  if (DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, kTextFactoryId, &made) < 0 ||
      made.As(&text_factory_) < 0 ||
      text_factory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                      DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, kNominalSize, L"",
                                      &spine_format_) < 0 ||
      text_factory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, kNominalSize, L"",
                                      &row_format_) < 0) {
    spine_format_.Reset();
    return false;
  }
  for (IDWriteTextFormat* format : {spine_format_.Get(), row_format_.Get()}) {
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    ComPtr<IDWriteInlineObject> ellipsis;
    if (text_factory_->CreateEllipsisTrimmingSign(format, &ellipsis) >= 0) {
      const DWRITE_TRIMMING trimming{
          .granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER, .delimiter = 0, .delimiterCount = 0};
      format->SetTrimming(&trimming, ellipsis.Get());
    }
  }
  return true;
}

// The inlay's panels and text, drawn with Direct2D into its target (its own BeginDraw).
void CaseStyle::draw_inlay(ID2D1DeviceContext& target, const video::layout::InlayLayout& inlay,
                           const video::layout::ReleaseText& text, const video::layout::SpineArt& art) {
  ComPtr<ID2D1SolidColorBrush> brush;
  if (target.CreateSolidColorBrush(D2D1::ColorF(kPaper), &brush) < 0) {
    return;
  }
  const auto line = [this, &target, &brush](const std::wstring& words, IDWriteTextFormat& format,
                                            const Box& box, float size, DWRITE_TEXT_ALIGNMENT alignment,
                                            std::uint32_t colour) {
    ComPtr<IDWriteTextLayout> laid;
    if (words.empty() || text_factory_->CreateTextLayout(words.c_str(), static_cast<UINT32>(words.size()),
                                                         &format, std::max(box.width(), 1.0F),
                                                         std::max(box.height(), 1.0F), &laid) < 0) {
      return;
    }
    laid->SetFontSize(size,
                      DWRITE_TEXT_RANGE{.startPosition = 0, .length = static_cast<UINT32>(words.size())});
    laid->SetTextAlignment(alignment);
    brush->SetColor(D2D1::ColorF(colour));
    target.DrawTextLayout(D2D1::Point2F(box.left, box.top), laid.Get(), brush.Get(),
                          D2D1_DRAW_TEXT_OPTIONS_NONE);
  };
  // The back's tracklist, recorded first, then laid in blurred.
  ComPtr<ID2D1CommandList> list;
  ComPtr<ID2D1Image> drawn;
  target.GetTarget(drawn.GetAddressOf());
  if (target.CreateCommandList(&list) >= 0) {
    target.SetTarget(list.Get());
    target.BeginDraw();
    const Box& rows = inlay.tracklist;
    const float size = inlay.row_height * kRowText;
    line(text.spine, *spine_format_.Get(),
         Box{.left = rows.left,
             .top = rows.top - (inlay.row_height * kTitleRows),
             .right = rows.right,
             .bottom = rows.top},
         inlay.row_height, DWRITE_TEXT_ALIGNMENT_LEADING, kInk);
    for (std::uint32_t at = 0; at < std::min<std::uint32_t>(text.track_count, video::layout::kInlayTracks);
         ++at) {
      const float top = rows.top + (static_cast<float>(at) * inlay.row_height);
      line(text.tracks.at(at), *row_format_.Get(),
           Box{.left = rows.left, .top = top, .right = rows.right, .bottom = top + inlay.row_height}, size,
           DWRITE_TEXT_ALIGNMENT_LEADING, kInk);
    }
    line(text.label, *row_format_.Get(),
         Box{.left = rows.left,
             .top = rows.bottom,
             .right = rows.right,
             .bottom = rows.bottom + inlay.row_height},
         size, DWRITE_TEXT_ALIGNMENT_TRAILING, kInk);
    (void)target.EndDraw();
    (void)list->Close();
    target.SetTarget(drawn.Get());
  }
  target.BeginDraw();
  target.Clear(D2D1::ColorF(kPaper));
  ComPtr<ID2D1Effect> blur;
  if (list != nullptr && target.CreateEffect(CLSID_D2D1GaussianBlur, &blur) >= 0) {
    blur->SetInput(0, list.Get());
    (void)blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION,
                         std::max(kLeastBlur, inlay.row_height * kBlur));
    target.DrawImage(blur.Get());
  }
  // Both spines: the hinge's from the cover's left edge, the opening's from its right (Art), centred
  // across the narrower's width.
  const float narrower = std::min(inlay.left_spine.width(), inlay.right_spine.width());
  const bool wrapped = art.known && look_.spine_ground == video::layout::SpineGround::Art;
  draw_spine(target, inlay, inlay.left_spine, narrower, text,
             wrapped ? std::span(art.left) : std::span<const std::uint32_t>{}, *brush.Get());
  draw_spine(target, inlay, inlay.right_spine, narrower, text,
             wrapped ? std::span(art.right) : std::span<const std::uint32_t>{}, *brush.Get());
  target.SetTransform(D2D1::Matrix3x2F::Identity());
  (void)target.EndDraw();
}

void CaseStyle::draw_spine(ID2D1DeviceContext& target, const video::layout::InlayLayout& inlay,
                           const Box& spine, float narrower, const video::layout::ReleaseText& text,
                           std::span<const std::uint32_t> strip, ID2D1SolidColorBrush& brush) {
  constexpr float kBandHeight = 1.45F;  // a scrim's band behind the text, of its size
  constexpr float kLeastScale = 0.7F;   // the parts smaller to fit, down to this
  constexpr float kPartGap = 1.2F;      // between parts, of the text's size
  constexpr float kHalf = 0.5F;
  target.SetTransform(D2D1::Matrix3x2F::Identity());
  const SpineInk inked = spine_ground(target, rect(spine), strip, brush);
  // The text along the length, from its start (the top reading down, the bottom reading up), its
  // letters' tops toward the opening's side reading down (a quarter turn clockwise), the hinge's up.
  const float across = (spine.width() - narrower) * kHalf;
  const bool up = look_.spine_reads == video::layout::SpineReads::Up;
  const auto length = static_cast<float>(inlay.height);
  target.SetTransform(up ? D2D1::Matrix3x2F::Rotation(-kQuarterTurn) *
                               D2D1::Matrix3x2F::Translation(spine.left + across, length)
                         : D2D1::Matrix3x2F::Rotation(kQuarterTurn) *
                               D2D1::Matrix3x2F::Translation(spine.right - across, 0.0F));
  const Box& line_box = inlay.spine_text;  // (its top and size across; its start along)
  const float ends = line_box.left;
  const float size = inlay.spine_size;
  if (inked.band > 0.0F) {
    const float middle = (line_box.top + line_box.bottom) * kHalf;
    const float half = size * kBandHeight * kHalf;
    brush.SetColor(D2D1::ColorF(inked.band_colour, inked.band));
    target.FillRectangle(D2D1::RectF(0.0F, middle - half, length, middle + half), &brush);
  }
  // Each part laid out at its size, measured; placed (spine.h), then drawn in its room.
  const std::array<IDWriteTextFormat*, video::layout::kSpineParts> formats{
      spine_format_.Get(), spine_format_.Get(), row_format_.Get()};
  const std::array<float, video::layout::kSpineParts> sizes{size, size, size * kLabelSize};
  std::array<ComPtr<IDWriteTextLayout>, video::layout::kSpineParts> laid;
  std::array<float, video::layout::kSpineParts> widths{};
  for (std::size_t part = 0; part < laid.size(); ++part) {
    const std::wstring& words = text.spine_parts.at(part);
    if (words.empty() ||
        text_factory_->CreateTextLayout(words.c_str(), static_cast<UINT32>(words.size()), formats.at(part),
                                        length, line_box.height(), laid.at(part).GetAddressOf()) < 0) {
      laid.at(part).Reset();
      continue;
    }
    const DWRITE_TEXT_RANGE all{.startPosition = 0, .length = static_cast<UINT32>(words.size())};
    laid.at(part)->SetFontSize(sizes.at(part), all);
    DWRITE_TEXT_METRICS metrics{};
    if (laid.at(part)->GetMetrics(&metrics) >= 0) {
      widths.at(part) = metrics.widthIncludingTrailingWhitespace;
    }
  }
  const video::layout::SpineSpans spans =
      video::layout::spine_spans(widths, std::max(length - ends - ends, 1.0F), size * kPartGap, kLeastScale);
  for (std::size_t part = 0; part < laid.size(); ++part) {
    auto* const layout = laid.at(part).Get();
    const video::layout::SpineSpan& span = spans.parts.at(part);
    if (layout == nullptr || span.room <= 0.0F) {
      continue;
    }
    const DWRITE_TEXT_RANGE all{.startPosition = 0,
                                .length = static_cast<UINT32>(text.spine_parts.at(part).size())};
    layout->SetFontSize(sizes.at(part) * spans.scale, all);
    // (One pixel of slack: measured widths are fractional.)
    (void)layout->SetMaxWidth(span.room + 1.0F);
    brush.SetColor(D2D1::ColorF(part + 1 == video::layout::kSpineParts ? inked.quiet : inked.ink));
    target.DrawTextLayout(D2D1::Point2F(ends + span.start, line_box.top), layout, &brush,
                          D2D1_DRAW_TEXT_OPTIONS_CLIP);
  }
}

video::layout::SpineArt CaseStyle::spine_art(const CoverPixels& cover, const Box& crop) noexcept {
  video::layout::SpineArt art;
  video::layout::make_spine_art(std::as_bytes(std::span(cover.pixels)), cover.width, cover.height, crop, art);
  return art;
}

// A release's inlay as a texture with its smaller sizes, for its case's `shape`: drawn with
// Direct2D into a texture of its own, then copied into the one kept. Outside the picture's own
// drawing.
ComPtr<ID3D11ShaderResourceView> CaseStyle::inlay_texture(ID2D1DeviceContext& target,
                                                          const video::layout::ReleaseText& text,
                                                          const video::layout::CaseShape& shape, float side,
                                                          const video::layout::SpineArt& art) {
  constexpr float kPlainDpi = 96.0F;
  ComPtr<ID3D11ShaderResourceView> made;
  if (broken_ || !ready_text()) {
    return made;
  }
  const video::layout::InlayLayout inlay = video::layout::inlay_layout(shape, side / shape.width, kMostInlay);
  D3D11_TEXTURE2D_DESC description{};
  description.Width = inlay.width;
  description.Height = inlay.height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags =
      static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
  D3D11_TEXTURE2D_DESC kept = description;
  kept.MipLevels = 0;
  kept.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
  ComPtr<ID3D11Texture2D> drawn;
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<IDXGISurface> surface;
  ComPtr<ID2D1Bitmap1> bitmap;
  const D2D1_BITMAP_PROPERTIES1 as_target{
      .pixelFormat = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
      .dpiX = kPlainDpi,
      .dpiY = kPlainDpi,
      .bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET,
      .colorContext = nullptr};
  if (device_->CreateTexture2D(&description, nullptr, drawn.GetAddressOf()) < 0 || drawn.As(&surface) < 0 ||
      target.CreateBitmapFromDxgiSurface(surface.Get(), &as_target, &bitmap) < 0 ||
      device_->CreateTexture2D(&kept, nullptr, texture.GetAddressOf()) < 0 ||
      device_->CreateShaderResourceView(texture.Get(), nullptr, made.GetAddressOf()) < 0) {
    return nullptr;
  }
  // Direct2D's own target and transform, kept as they were.
  ComPtr<ID2D1Image> before;
  target.GetTarget(before.GetAddressOf());
  D2D1_MATRIX_3X2_F transform{};
  target.GetTransform(&transform);
  target.SetTarget(bitmap.Get());
  target.SetTransform(D2D1::Matrix3x2F::Identity());
  draw_inlay(target, inlay, text, art);
  target.SetTarget(before.Get());
  target.SetTransform(transform);
  context_->CopySubresourceRegion(texture.Get(), 0, 0, 0, 0, drawn.Get(), 0, nullptr);
  context_->GenerateMips(made.Get());
  return made;
}

void CaseStyle::set_current(ID2D1DeviceContext& target, const CoverPixels& cover) {
  if (fill_ || broken_) {
    flat_.set_current(target, cover);
    if (fill_) {
      return;
    }
  }
  kept_ready_ = false;
  current_.cover = cover_texture(cover);
  current_.crop = video::layout::fill_crop(Box{.left = 0.0F, .top = 0.0F, .right = 1.0F, .bottom = 1.0F},
                                           static_cast<float>(cover.width), static_cast<float>(cover.height));
  // (Its text came first: its inlay drawn again, its spines from this cover.)
  current_art_ = spine_art(cover, current_.crop);
  if (current_text_key_ != 0 && current_art_.known && look_.spine_ground == video::layout::SpineGround::Art) {
    current_.inlay = inlay_texture(target, current_text_, forms_.at(current_form_).shape,
                                   current_spot_.slot.width(), current_art_);
  }
}

void CaseStyle::set_current_text(ID2D1DeviceContext& target, const video::layout::ReleaseText& text) {
  const std::uint64_t key = video::layout::release_text_key(text);
  if (broken_ || key == current_text_key_) {
    return;
  }
  current_text_key_ = key;
  kept_ready_ = false;
  // Its case as thick as its discs (drawn so from the next picture), its inlay laid out for it. Kept
  // while the cover fills the middle (no case), for a layout changed in place to draw it again.
  current_form_ = std::min(video::layout::disc_steps(text.discs), video::layout::kMostDiscSteps);
  current_text_ = text;
  current_.inlay = fill_ ? nullptr
                         : inlay_texture(target, text, forms_.at(current_form_).shape,
                                         current_spot_.slot.width(), current_art_);
}

namespace {

// A release's case as thick as its discs.
std::uint32_t form_for(const video::layout::ReleaseText& text) noexcept {
  return std::min(video::layout::disc_steps(text.discs), video::layout::kMostDiscSteps);
}

// A cover's square, of its pixels.
video::layout::Box crop_for(const CoverPixels& cover) noexcept {
  return video::layout::fill_crop(
      video::layout::Box{.left = 0.0F, .top = 0.0F, .right = 1.0F, .bottom = 1.0F},
      static_cast<float>(cover.width), static_cast<float>(cover.height));
}

}  // namespace

void CaseStyle::rekeep(ID2D1DeviceContext& target, Kept& known, const CoverPixels& cover,
                       const std::shared_ptr<const video::layout::ReleaseText>& text) {
  const bool resized = known.width != cover.width || known.height != cover.height;
  const bool retold =
      text != nullptr && (known.text == nullptr || video::layout::release_text_key(*text) !=
                                                       video::layout::release_text_key(*known.text));
  if (!resized && !retold) {
    return;
  }
  kept_ready_ = false;
  if (resized) {
    known.textures.crop = crop_for(cover);
    known.textures.cover = cover_texture(cover);
    known.art = spine_art(cover, known.textures.crop);
    known.width = cover.width;
    known.height = cover.height;
  }
  if (retold) {
    known.text = text;
    known.form = form_for(*text);
  }
  // (Its inlay drawn again for its text, or for its spines' ground when that is the cover's edges.)
  if (known.text != nullptr && (retold || look_.spine_ground == video::layout::SpineGround::Art)) {
    known.textures.inlay =
        inlay_texture(target, *known.text, forms_.at(known.form).shape, grid_side_, known.art);
  }
}

void CaseStyle::keep(ID2D1DeviceContext& target, std::uint64_t key, const CoverPixels& cover,
                     const std::shared_ptr<const video::layout::ReleaseText>& text) {
  if (broken_) {
    flat_.keep(target, key, cover, text);
    return;
  }
  if (key == 0) {
    return;
  }
  if (Kept* const known = find(key)) {
    rekeep(target, *known, cover, text);  // kept already: made again only at another size, or for other text
    return;
  }
  kept_ready_ = false;
  // A free place, else the one out of the band the longest.
  Kept* place = nullptr;
  for (Kept& kept : kept_) {
    if (kept.key == 0) {
      place = &kept;
      break;
    }
    if (!kept.shown && (place == nullptr || kept.left_at < place->left_at)) {
      place = &kept;
    }
  }
  if (place == nullptr) {
    return;  // (cannot be: there are more places than slots)
  }
  // Its case as thick as its discs; its inlay laid out for that case.
  const std::uint32_t form = text != nullptr ? form_for(*text) : 0;
  const Box crop = crop_for(cover);
  const video::layout::SpineArt art = spine_art(cover, crop);
  ComPtr<ID3D11ShaderResourceView> inlay =
      text != nullptr ? inlay_texture(target, *text, forms_.at(form).shape, grid_side_, art) : nullptr;
  *place = Kept{.textures = Textures{.cover = cover_texture(cover), .inlay = std::move(inlay), .crop = crop},
                .text = text,
                .art = art,
                .left_at = Clock::now(),
                .key = key,
                .form = form,
                .width = cover.width,
                .height = cover.height,
                .shown = false};
}

void CaseStyle::find_near(std::span<Drawn> drawn) noexcept {
  static_assert(Drawn::kMostNear == kNearCases);
  for (Drawn& one : drawn) {
    one.fallen = video::layout::case_shadow(*one.shape, one.spot.frame, one.pose, kWall);
  }
  const auto overlap = [](const Box& one, const Box& other) {
    return one.left < other.right && other.left < one.right && one.top < other.bottom &&
           other.top < one.bottom;
  };
  for (std::size_t at = 0; at < drawn.size(); ++at) {
    Drawn& one = drawn[at];
    // Those drawn after it over it (nearer: they lie over it), the first two.
    one.over_count = 0;
    const Box bounds = video::layout::case_bounds(*one.shape, one.spot.frame, one.pose);
    for (std::size_t later = at + 1; later < drawn.size() && one.over_count < Drawn::kMostNear; ++later) {
      if (overlap(bounds, video::layout::case_bounds(*drawn[later].shape, drawn[later].spot.frame,
                                                     drawn[later].pose))) {
        one.over.at(one.over_count++) = static_cast<std::uint8_t>(later);
      }
    }
    one.neighbor_count = 0;
    std::array<float, Drawn::kMostNear> how_far{};
    for (std::size_t other = 0; other < drawn.size(); ++other) {
      if (other == at || !overlap(one.tile, drawn[other].tile)) {
        continue;
      }
      const float across = drawn[other].fallen.centre_x - one.fallen.centre_x;
      const float down = drawn[other].fallen.centre_y - one.fallen.centre_y;
      const float apart = (across * across) + (down * down);
      // (Kept nearest first: the farther of two pushed out.)
      std::size_t place = one.neighbor_count;
      while (place > 0 && how_far.at(place - 1) > apart) {
        --place;
      }
      if (place >= Drawn::kMostNear) {
        continue;
      }
      for (std::size_t moved = std::min<std::size_t>(one.neighbor_count, Drawn::kMostNear - 1); moved > place;
           --moved) {
        how_far.at(moved) = how_far.at(moved - 1);
        one.neighbors.at(moved) = one.neighbors.at(moved - 1);
      }
      how_far.at(place) = apart;
      one.neighbors.at(place) = static_cast<std::uint8_t>(other);
      one.neighbor_count =
          static_cast<std::uint8_t>(std::min<std::size_t>(one.neighbor_count + 1U, Drawn::kMostNear));
    }
  }
}

void CaseStyle::draw_case(const Drawn& drawn, std::span<const Drawn> drawn_all, bool factor) {
  const video::layout::CaseShape& shape = *drawn.shape;
  const Textures& textures = *drawn.textures;
  const Box& tile = drawn.tile;
  CaseConstants constants;
  put_own(constants, look_, shape, video::layout::case_matrices(shape, drawn.spot.frame, drawn.pose, tile));
  constants.print_crop = {textures.crop.left, textures.crop.top, textures.crop.width(),
                          textures.crop.height()};
  constants.look = {drawn.dim, textures.cover != nullptr ? 1.0F : 0.0F,
                    textures.inlay != nullptr ? 1.0F : 0.0F, factor ? 1.0F : 0.0F};
  // The neighbors' shadows and the sky they hide, on this case.
  for (std::size_t which = 0; which < drawn.neighbor_count; ++which) {
    put_neighbor(constants, which, drawn.spot.frame, tile, drawn.fallen,
                 drawn_all[drawn.neighbors.at(which)].fallen);
  }
  const bool halved = drawn.neighbor_count > 0 && near_target_ != nullptr;
  constants.neighbors = {static_cast<float>(drawn.neighbor_count), kWall.spread,
                         halved ? 1.0F / static_cast<float>(near_width_) : 0.0F,
                         halved ? 1.0F / static_cast<float>(near_height_) : 0.0F};
  // What the cases drawn over it cover is not drawn: their outlines moved in a little (their smoothed
  // rims) and far enough that their rounded corners, short of the outline's, fill the rest (r (sqrt 2 -
  // 1) along the diagonal, which an edge d in moves sqrt 2 d: d at least 0.29 r).
  constexpr float kOverRim = 2.0F;
  constexpr float kCornerShare = 0.3F;
  constants.over_by = {0.0F, 0.0F, tile.width(), tile.height()};
  std::size_t covers = 0;
  for (std::size_t which = 0; which < drawn.over_count; ++which) {
    const Drawn& other = drawn_all[drawn.over.at(which)];
    covers += put_cover(constants, covers, tile,
                        video::layout::inset_outline(
                            video::layout::case_outline(*other.shape, other.spot.frame, other.pose),
                            kOverRim + (kCornerShare * other.shape->corner * other.spot.frame.scale)))
                  ? 1
                  : 0;
  }
  if (glowing_) {
    const Box& place = visual_light_.place;
    constants.visual = {tile.left - place.left, 1.0F / std::max(place.width(), 1.0F), kVisualStrength,
                        glow_above_ ? -1.0F : 1.0F};
  }
  constants.above = {surround_.above[0], surround_.above[1], surround_.above[2], 0.0F};
  constants.below = {surround_.below[0], surround_.below[1], surround_.below[2], 0.0F};
  write(*context_.Get(), *case_constants_.Get(), constants);
  if (halved) {
    draw_near_half(drawn, covers);
  }
  draw_into_tile(drawn, covers, halved);
  lay_tile(tile, factor);
}

// The cases drawn over this one (put_cover) into the depth only, at its very front (no pixel shader):
// its pixels under them are tested away before they are worked out.
void CaseStyle::draw_covers(std::size_t covers) {
  constexpr UINT kCoverVertices = 18;  // (case_shaders.hlsl cover_vs: six triangles each)
  if (covers == 0) {
    return;
  }
  ID3D11DeviceContext1& context = *context_.Get();
  context.IASetInputLayout(nullptr);
  context.IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context.VSSetShader(cover_vertex_.Get(), nullptr, 0);
  context.VSSetConstantBuffers(0, 1, case_constants_.GetAddressOf());
  context.PSSetShader(nullptr, nullptr, 0);
  context.RSSetState(plain_.Get());
  context.OMSetBlendState(nullptr, nullptr, D3D11_DEFAULT_SAMPLE_MASK);
  context.OMSetDepthStencilState(depth_.Get(), 0);
  context.Draw(kCoverVertices * static_cast<UINT>(covers), 0);
}

// The case's mesh as the vertex stage takes it, its constants for both stages.
void CaseStyle::set_mesh(const Drawn& drawn) {
  constexpr UINT kStride = sizeof(video::layout::CaseVertex);
  constexpr UINT kOffset = 0;
  ID3D11DeviceContext1& context = *context_.Get();
  context.IASetInputLayout(input_.Get());
  context.IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context.IASetVertexBuffers(0, 1, drawn.mesh->vertices.GetAddressOf(), &kStride, &kOffset);
  context.IASetIndexBuffer(drawn.mesh->indices.Get(), DXGI_FORMAT_R16_UINT, 0);
  context.VSSetShader(case_vertex_.Get(), nullptr, 0);
  context.VSSetConstantBuffers(0, 1, case_constants_.GetAddressOf());
  context.PSSetConstantBuffers(0, 1, case_constants_.GetAddressOf());
}

// The neighbors' light and sky at half the tile's size (a quarter of its pixels: they change slowly),
// with the cases drawn over it first: the tile's pixels take them from there (case_shaders.hlsl
// near_ps, from_half).
void CaseStyle::draw_near_half(const Drawn& drawn, std::size_t covers) {
  ID3D11DeviceContext1& context = *context_.Get();
  const D3D11_VIEWPORT in_half{.TopLeftX = 0.0F,
                               .TopLeftY = 0.0F,
                               .Width = drawn.tile.width() / kNearShrink,
                               .Height = drawn.tile.height() / kNearShrink,
                               .MinDepth = 0.0F,
                               .MaxDepth = 1.0F};
  // (Cleared to a facing no surface has: nothing there.)
  constexpr std::array<float, 4> kNothing{1.0F, 1.0F, 0.0F, 0.0F};
  context.OMSetRenderTargets(1, near_target_.GetAddressOf(), near_depth_.Get());
  context.RSSetViewports(1, &in_half);
  context.ClearRenderTargetView(near_target_.Get(), kNothing.data());
  context.ClearDepthStencilView(near_depth_.Get(), D3D11_CLEAR_DEPTH, 1.0F, 0);
  draw_covers(covers);
  set_mesh(drawn);
  context.PSSetShader(near_pixel_.Get(), nullptr, 0);
  context.RSSetState(solid_.Get());
  context.OMSetBlendState(nullptr, nullptr, D3D11_DEFAULT_SAMPLE_MASK);
  context.OMSetDepthStencilState(depth_.Get(), 0);
  context.DrawIndexed(drawn.mesh->count, 0, 0);  // (the lid too: in front, it is what shows)
}

// Into the tile: cleared, the cases over it into its depth, the case's solid parts, then its clear lid
// over them.
void CaseStyle::draw_into_tile(const Drawn& drawn, std::size_t covers, bool halved) {
  ID3D11DeviceContext1& context = *context_.Get();
  const Textures& textures = *drawn.textures;
  const D3D11_VIEWPORT in_tile{.TopLeftX = 0.0F,
                               .TopLeftY = 0.0F,
                               .Width = drawn.tile.width(),
                               .Height = drawn.tile.height(),
                               .MinDepth = 0.0F,
                               .MaxDepth = 1.0F};
  constexpr std::array<float, 4> kClear{0.0F, 0.0F, 0.0F, 0.0F};
  context.OMSetRenderTargets(1, tile_target_.GetAddressOf(), tile_depth_.Get());
  context.RSSetViewports(1, &in_tile);
  context.ClearRenderTargetView(tile_target_.Get(), kClear.data());
  context.ClearDepthStencilView(tile_depth_.Get(), D3D11_CLEAR_DEPTH, 1.0F, 0);
  draw_covers(covers);
  set_mesh(drawn);
  const std::array<ID3D11ShaderResourceView*, kCaseTextures> pictures{
      textures.cover.Get(), textures.inlay.Get(), glowing_ ? glow_view_.Get() : nullptr,
      halved ? near_view_.Get() : nullptr};
  context.PSSetShaderResources(0, static_cast<UINT>(pictures.size()), pictures.data());
  context.PSSetSamplers(0, 1, sampler_.GetAddressOf());
  context.PSSetSamplers(1, 1, even_.GetAddressOf());  // (the half-size buffer, stretched)
  context.RSSetState(solid_.Get());
  context.OMSetBlendState(nullptr, nullptr, D3D11_DEFAULT_SAMPLE_MASK);
  context.OMSetDepthStencilState(depth_.Get(), 0);
  context.PSSetShader(case_pixel_.Get(), nullptr, 0);
  context.DrawIndexed(drawn.mesh->lid_first, 0, 0);
  context.PSSetShader(lid_pixel_.Get(), nullptr, 0);
  context.OMSetBlendState(over_.Get(), nullptr, D3D11_DEFAULT_SAMPLE_MASK);
  context.OMSetDepthStencilState(depth_test_.Get(), 0);
  context.DrawIndexed(drawn.mesh->count - drawn.mesh->lid_first, drawn.mesh->lid_first, 0);
  // (All of them let go: the half-size buffer is drawn into again for the next case.)
  constexpr std::array<ID3D11ShaderResourceView*, kCaseTextures> kNone{};
  context.PSSetShaderResources(0, static_cast<UINT>(kNone.size()), kNone.data());
}

// Into the picture: the tile's samples over what lies there - or, `factor`, into the factor's buffer
// (the kept band's pixels alone: the tile moved by its corner).
void CaseStyle::lay_tile(const Box& tile, bool factor) {
  ID3D11DeviceContext1& context = *context_.Get();
  const float left = factor ? kept_box_.left : 0.0F;
  const float top = factor ? kept_box_.top : 0.0F;
  const float width = factor ? kept_box_.width() : output_width_;
  const float height = factor ? kept_box_.height() : output_height_;
  const D3D11_VIEWPORT whole{.TopLeftX = 0.0F,
                             .TopLeftY = 0.0F,
                             .Width = width,
                             .Height = height,
                             .MinDepth = 0.0F,
                             .MaxDepth = 1.0F};
  context.OMSetRenderTargets(1, factor ? factor_target_.GetAddressOf() : output_.GetAddressOf(), nullptr);
  context.RSSetViewports(1, &whole);
  context.RSSetState(plain_.Get());
  context.OMSetDepthStencilState(no_depth_.Get(), 0);
  context.IASetInputLayout(nullptr);
  context.IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  context.VSSetShader(place_vertex_.Get(), nullptr, 0);
  context.VSSetConstantBuffers(1, 1, place_constants_.GetAddressOf());
  context.PSSetConstantBuffers(1, 1, place_constants_.GetAddressOf());
  PlaceConstants place;
  place.rect = {tile.left - left, tile.top - top, tile.right - left, tile.bottom - top};
  place.target = {width, height, tile.left - left, tile.top - top};
  write(context, *place_constants_.Get(), place);
  context.PSSetShader(tile_pixel_.Get(), nullptr, 0);
  context.PSSetShaderResources(0, 1, tile_view_.GetAddressOf());
  context.Draw(4, 0);
  constexpr std::array<ID3D11ShaderResourceView*, 1> kNone{};
  context.PSSetShaderResources(0, 1, kNone.data());
}

void CaseStyle::glow(const Box& band) {
  glowing_ = false;
  const VisualLight& light = visual_light_;
  if (!lights() || light.view == nullptr || light.place.width() <= 0.0F || light.place.height() <= 0.0F) {
    return;
  }
  if (glow_target_ == nullptr) {
    D3D11_TEXTURE2D_DESC description{};
    description.Width = kGlowColumns;
    description.Height = 1;
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags =
        static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
    ComPtr<ID3D11Texture2D> made;
    if (device_->CreateTexture2D(&description, nullptr, made.GetAddressOf()) < 0 ||
        device_->CreateRenderTargetView(made.Get(), nullptr, glow_target_.GetAddressOf()) < 0 ||
        device_->CreateShaderResourceView(made.Get(), nullptr, glow_view_.GetAddressOf()) < 0) {
      glow_target_.Reset();
      glow_view_.Reset();
      return;
    }
  }
  // The strip: the share of the picture's height nearest the band (its bottom when the band lies below).
  glow_above_ = (light.place.top + light.place.bottom) < (band.top + band.bottom);
  const float top = light.within[1];
  const float bottom = light.within[3];
  const float cut =
      glow_above_ ? bottom - ((bottom - top) * kGlowStrip) : top + ((bottom - top) * kGlowStrip);
  ID3D11DeviceContext1& context = *context_.Get();
  PlaceConstants place;
  place.rect = {0.0F, 0.0F, static_cast<float>(kGlowColumns), 1.0F};
  place.target = {static_cast<float>(kGlowColumns), 1.0F, 0.0F, 0.0F};
  place.source = {light.within[0], glow_above_ ? cut : top, light.within[2], glow_above_ ? bottom : cut};
  write(context, *place_constants_.Get(), place);
  const D3D11_VIEWPORT row{.TopLeftX = 0.0F,
                           .TopLeftY = 0.0F,
                           .Width = static_cast<float>(kGlowColumns),
                           .Height = 1.0F,
                           .MinDepth = 0.0F,
                           .MaxDepth = 1.0F};
  // (Its target first: the card, read here, may be the one bound before.)
  context.OMSetRenderTargets(1, glow_target_.GetAddressOf(), nullptr);
  context.RSSetViewports(1, &row);
  context.RSSetState(plain_.Get());
  context.OMSetBlendState(nullptr, nullptr, D3D11_DEFAULT_SAMPLE_MASK);
  context.OMSetDepthStencilState(no_depth_.Get(), 0);
  context.IASetInputLayout(nullptr);
  context.IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  context.VSSetShader(place_vertex_.Get(), nullptr, 0);
  context.VSSetConstantBuffers(1, 1, place_constants_.GetAddressOf());
  context.PSSetConstantBuffers(1, 1, place_constants_.GetAddressOf());
  context.PSSetShader(glow_pixel_.Get(), nullptr, 0);
  const std::array<ID3D11ShaderResourceView*, 1> picture{light.view};
  context.PSSetShaderResources(0, 1, picture.data());
  context.PSSetSamplers(1, 1, even_.GetAddressOf());
  context.Draw(4, 0);
  constexpr std::array<ID3D11ShaderResourceView*, 1> kNone{};
  context.PSSetShaderResources(0, 1, kNone.data());
  glowing_ = true;
}

bool CaseStyle::ready_shades(const Box& band) {
  const std::uint32_t scale = std::clamp<std::uint32_t>(shadow_scale_, 1, kMostShadowScale);
  const auto across = static_cast<std::uint32_t>(std::max(band.width(), 1.0F));
  const auto down = static_cast<std::uint32_t>(std::max(band.height(), 1.0F));
  const std::uint32_t width = (across + scale - 1) / scale;
  const std::uint32_t height = (down + scale - 1) / scale;
  if (shades_target_ != nullptr && shades_width_ == width && shades_height_ == height &&
      shades_scale_ == scale) {
    return true;
  }
  shades_target_.Reset();
  shades_view_.Reset();
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_R8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags =
      static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
  ComPtr<ID3D11Texture2D> made;
  if (device_->CreateTexture2D(&description, nullptr, made.GetAddressOf()) < 0 ||
      device_->CreateRenderTargetView(made.Get(), nullptr, shades_target_.GetAddressOf()) < 0 ||
      device_->CreateShaderResourceView(made.Get(), nullptr, shades_view_.GetAddressOf()) < 0) {
    shades_target_.Reset();
    shades_view_.Reset();
    return false;
  }
  shades_width_ = width;
  shades_height_ = height;
  shades_scale_ = scale;
  return true;
}

void CaseStyle::draw_shadows(std::span<const Drawn> drawn, const Box& band) {
  // (No ground, no shadows on it: the visualizer is all that lies there.)
  if (drawn.empty() || band.empty() || ground_share_ <= 0.0F || !ready_shades(band)) {
    return;
  }
  ID3D11DeviceContext1& context = *context_.Get();
  const auto scale = static_cast<float>(shades_scale_);
  // Into the buffer: each shadow's quad, in the band's pixels (the buffer's viewport scales them down).
  const D3D11_VIEWPORT in_buffer{.TopLeftX = 0.0F,
                                 .TopLeftY = 0.0F,
                                 .Width = static_cast<float>(shades_width_),
                                 .Height = static_cast<float>(shades_height_),
                                 .MinDepth = 0.0F,
                                 .MaxDepth = 1.0F};
  constexpr std::array<float, 4> kClear{0.0F, 0.0F, 0.0F, 0.0F};
  context.OMSetRenderTargets(1, shades_target_.GetAddressOf(), nullptr);
  context.ClearRenderTargetView(shades_target_.Get(), kClear.data());
  context.RSSetViewports(1, &in_buffer);
  context.RSSetState(plain_.Get());
  context.OMSetDepthStencilState(no_depth_.Get(), 0);
  context.OMSetBlendState(gather_.Get(), nullptr, D3D11_DEFAULT_SAMPLE_MASK);
  context.IASetInputLayout(nullptr);
  context.IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  context.VSSetShader(place_vertex_.Get(), nullptr, 0);
  context.VSSetConstantBuffers(1, 1, place_constants_.GetAddressOf());
  context.PSSetConstantBuffers(1, 1, place_constants_.GetAddressOf());
  context.PSSetShader(shadow_pixel_.Get(), nullptr, 0);
  Box shaded{
      .left = band.right, .top = band.bottom, .right = band.left, .bottom = band.top};  // (all of them)
  for (const Drawn& one : drawn) {
    // The case in this pose carried along the light to the wall behind it, seen; softened by how far.
    // And the sky it hides from the wall near it (its occlusion), as far as that shows.
    const video::layout::CaseShadow& fallen = one.fallen;
    PlaceConstants place;
    const float around = video::layout::occlusion_reach(fallen, kWall) * fallen.pixels_a_millimetre;
    Box drawn_over{.left = fallen.footprint.left - around,
                   .top = fallen.footprint.top - around,
                   .right = fallen.footprint.right + around,
                   .bottom = fallen.footprint.bottom + around};
    for (std::size_t at = 0; at < fallen.count; ++at) {
      const float across = fallen.points.at(at).x;
      const float down = fallen.points.at(at).y;
      const float soft = fallen.points.at(at).travel * kWall.spread * fallen.pixels_a_millimetre;
      place.outline.at(2 * at) = across;
      place.outline.at((2 * at) + 1) = down;
      place.softness.at(at) = soft;
      const float reach = soft * kShadowReach;
      drawn_over = Box{.left = std::min(drawn_over.left, across - reach),
                       .top = std::min(drawn_over.top, down - reach),
                       .right = std::max(drawn_over.right, across + reach),
                       .bottom = std::max(drawn_over.bottom, down + reach)};
    }
    for (std::size_t at = 0; at < fallen.box.size(); ++at) {
      const video::layout::Vec3& corner = fallen.box.at(at);
      place.corners.at(4 * at) = corner.x;
      place.corners.at((4 * at) + 1) = corner.y;
      place.corners.at((4 * at) + 2) = corner.z;
    }
    place.wall = {fallen.wall_x, fallen.wall_y, fallen.wall, fallen.pixels_a_millimetre};
    place.footprint = {fallen.footprint.left, fallen.footprint.top, fallen.footprint.right,
                       fallen.footprint.bottom};
    place.occlusion = {(1.0F - kWall.direct) * (1.0F - one.dim), kWall.floor, std::max(around, 1.0F), 0.0F};
    // Under the case nothing of it shows: not drawn, a little in from its edge (its smoothed rim lets a
    // little through, and the buffer is stretched smoothly over the band: two of its pixels).
    const video::layout::CaseOutline own = video::layout::case_outline(*one.shape, one.spot.frame, one.pose);
    float turn = 0.0F;
    for (std::size_t at = 0; at < own.count; ++at) {
      const video::layout::CaseOutline::Point& here = own.points.at(at);
      const video::layout::CaseOutline::Point& next = own.points.at((at + 1) % own.count);
      place.covered.at(2 * at) = here.x;
      place.covered.at((2 * at) + 1) = here.y;
      turn += (here.x * next.y) - (next.x * here.y);
    }
    constexpr float kRim = 2.0F;
    constexpr float kStretched = 2.0F;  // the buffer's pixels its smooth stretch blends
    place.covered_by = {static_cast<float>(own.count), turn < 0.0F ? -1.0F : 1.0F,
                        (kStretched * scale) + kRim, 0.0F};
    shaded = Box{.left = std::min(shaded.left, drawn_over.left),
                 .top = std::min(shaded.top, drawn_over.top),
                 .right = std::max(shaded.right, drawn_over.right),
                 .bottom = std::max(shaded.bottom, drawn_over.bottom)};
    place.rect = {drawn_over.left - band.left, drawn_over.top - band.top, drawn_over.right - band.left,
                  drawn_over.bottom - band.top};
    place.target = {static_cast<float>(shades_width_) * scale, static_cast<float>(shades_height_) * scale,
                    0.0F, 0.0F};
    place.shade = {scale, kWall.direct * (1.0F - one.dim), 0.0F, static_cast<float>(fallen.count)};
    place.grid = {scale, band.left, band.top, 0.0F};
    write(context, *place_constants_.Get(), place);
    context.Draw(4, 0);
  }
  // Over the band where they fell: the buffer stretched back to the band's pixels (smoothly: the shade is
  // soft).
  shaded = Box{.left = std::max(band.left, std::floor(shaded.left)),
               .top = std::max(band.top, std::floor(shaded.top)),
               .right = std::min(band.right, std::ceil(shaded.right)),
               .bottom = std::min(band.bottom, std::ceil(shaded.bottom))};
  if (shaded.empty()) {
    return;
  }
  const D3D11_VIEWPORT whole{.TopLeftX = 0.0F,
                             .TopLeftY = 0.0F,
                             .Width = output_width_,
                             .Height = output_height_,
                             .MinDepth = 0.0F,
                             .MaxDepth = 1.0F};
  context.OMSetRenderTargets(1, output_.GetAddressOf(), nullptr);
  context.RSSetViewports(1, &whole);
  context.OMSetBlendState(over_.Get(), nullptr, D3D11_DEFAULT_SAMPLE_MASK);
  PlaceConstants place;
  place.rect = {shaded.left, shaded.top, shaded.right, shaded.bottom};
  place.target = {output_width_, output_height_, 0.0F, 0.0F};
  place.shade = {band.top, band.bottom, std::max(1.0F, band.height() * kShadowEdgeFade), ground_share_};
  place.grid = {scale, band.left, band.top, 0.0F};
  write(context, *place_constants_.Get(), place);
  context.PSSetShader(shades_pixel_.Get(), nullptr, 0);
  context.PSSetShaderResources(0, 1, shades_view_.GetAddressOf());
  context.PSSetSamplers(1, 1, even_.GetAddressOf());
  context.Draw(4, 0);
  const std::array<ID3D11ShaderResourceView*, 1> none{nullptr};
  context.PSSetShaderResources(0, 1, none.data());
}

void CaseStyle::draw(ID2D1DeviceContext& target, const video::layout::BandGeometry& geometry, bool fill,
                     std::span<const std::uint64_t> history, std::span<const std::uint64_t> next,
                     double seconds) {
  lie_ = {};
  if (broken_) {
    flat_.draw(target, geometry, fill, history, next, seconds);
    return;
  }
  const auto history_slots =
      std::min<std::size_t>({history.size(), std::size_t{slots_}, history_spots_.size()});
  const auto next_slots = std::min<std::size_t>({next.size(), std::size_t{slots_}, next_spots_.size()});
  const bool current_case = !fill && !fill_;
  const Shown shown = mark_shown(history.first(history_slots), next.first(next_slots), current_case);
  move_along(history.first(history_slots), next.first(next_slots));
  make_room(history.first(history_slots), next.first(next_slots), current_case);
  if (!ready_target(target)) {
    return;
  }
  // Each thickness shown: its tiles and meshes (made once, or again after they were let go).
  for (std::size_t at = 0; at < forms_.size(); ++at) {
    if (shown.at(at) && !ready_form(forms_.at(at))) {
      return;
    }
  }
  if (!ready_tile(shown)) {
    return;
  }
  // This picture's cases, the furthest first (overlapped or scattered, the nearer lie over them); each
  // as thick as its release's discs (the setting's, where no release is kept).
  const Textures empty;
  const video::layout::Liveliness liveliness = look_.liveliness;
  std::size_t count = 0;
  const auto add = [this, &count](const Spot& spot, const Form& form, const Box& tile, const Mesh& mesh,
                                  const Textures& textures, const CasePose& pose, float dim) {
    drawn_.at(count++) = Drawn{.spot = spot,
                               .pose = pose,
                               .tile = tile,
                               .shape = &form.shape,
                               .mesh = &mesh,
                               .textures = &textures,
                               .dim = dim,
                               .fallen = {},
                               .neighbors = {},
                               .neighbor_count = 0,
                               .over = {},
                               .over_count = 0};
  };
  for (std::size_t at = history_slots; at-- > 0;) {
    const Kept* kept = find(history[at]);
    const Form& form = forms_.at(kept != nullptr ? kept->form : 0);
    const Moved& moved = history_moved_.at(at);
    const Spot spot = scattered(side_spot(moved, history_spots_.at(at)), at, history[at]);
    add(spot, form, side_tile(moved, form.history_tiles.at(at)), form.grid_mesh,
        kept != nullptr ? kept->textures : empty,
        video::layout::case_pose(spot.rest, liveliness, history_share_.at(at), static_cast<std::uint32_t>(at),
                                 seconds),
        kHistoryDim);
  }
  for (std::size_t at = next_slots; at-- > 0;) {
    const Kept* kept = find(next[at]);
    const Form& form = forms_.at(kept != nullptr ? kept->form : 0);
    const Moved& moved = next_moved_.at(at);
    const Spot spot = scattered(side_spot(moved, next_spots_.at(at)), at, next[at]);
    add(spot, form, side_tile(moved, form.next_tiles.at(at)), form.grid_mesh,
        kept != nullptr ? kept->textures : empty,
        video::layout::case_pose(spot.rest, liveliness, next_share_.at(at),
                                 video::layout::kMostSlots + static_cast<std::uint32_t>(at), seconds),
        kNextDim);
  }
  if (current_case) {
    const Form& form = forms_.at(current_form_);
    add(current_spot_, form, form.current_tile, form.current_mesh, current_,
        video::layout::case_pose(current_spot_.rest, liveliness, current_share_, kCurrentPhase, seconds),
        0.0F);
  }
  find_near(std::span(drawn_).first(count));
  const std::span<const Drawn> cases = std::span(drawn_).first(count);
  lie_ = reach_of(cases);
  const Box whole = whole_of(geometry);
  // What Direct2D was asked to draw so far (the backdrop) goes onto the card first.
  (void)target.Flush();
  lock_->Enter();
  ComPtr<ID3DDeviceContextState> before;
  context_->SwapDeviceContextState(state_.Get(), before.GetAddressOf());
  glow(whole);
  draw_shadows(cases, whole);
  if (clock_ != nullptr) {
    clock_->mark(BandClock::Step::Shadows, nullptr);
  }
  draw_cases(cases, geometry);
  if (clock_ != nullptr) {
    clock_->mark(BandClock::Step::Cases, nullptr);
  }
  context_->SwapDeviceContextState(before.Get(), nullptr);
  lock_->Leave();
  if (fill) {
    flat_.draw_current(target, geometry.cover, true);
  }
}

// Where `cases` lie, in the canvas's units (reach()).
Box CaseStyle::reach_of(std::span<const Drawn> cases) const noexcept {
  if (cases.empty() || scale_ <= 0.0F) {
    return {};
  }
  Box pixels = video::layout::case_bounds(*cases.front().shape, cases.front().spot.frame, cases.front().pose);
  for (const Drawn& one : cases.subspan(1)) {
    const Box bounds = video::layout::case_bounds(*one.shape, one.spot.frame, one.pose);
    pixels = Box{.left = std::min(pixels.left, bounds.left),
                 .top = std::min(pixels.top, bounds.top),
                 .right = std::max(pixels.right, bounds.right),
                 .bottom = std::max(pixels.bottom, bounds.bottom)};
  }
  return scaled(pixels, 1.0F / scale_);
}

Box CaseStyle::whole_of(const video::layout::BandGeometry& geometry) const noexcept {
  return whole_of_box(geometry.room);
}

Box CaseStyle::whole_of_box(const Box& canvas) const noexcept {
  const Box pixels = scaled(canvas, scale_);
  return Box{.left = std::floor(pixels.left),
             .top = std::floor(pixels.top),
             .right = std::ceil(pixels.right),
             .bottom = std::ceil(pixels.bottom)};
}

Box CaseStyle::on_picture(const Box& whole) const noexcept {
  return Box{.left = std::max(whole.left, 0.0F),
             .top = std::max(whole.top, 0.0F),
             .right = std::min(whole.right, output_width_),
             .bottom = std::min(whole.bottom, output_height_)};
}

// The kept band's buffers, `box`'s size: what the picture held (its format), and the light's factor.
bool CaseStyle::ready_kept(const Box& box) {
  const auto width = static_cast<UINT>(box.width());
  const auto height = static_cast<UINT>(box.height());
  ComPtr<ID3D11Resource> output;
  output_->GetResource(output.GetAddressOf());
  ComPtr<ID3D11Texture2D> picture;
  if (output.As(&picture) < 0) {
    return false;
  }
  D3D11_TEXTURE2D_DESC described{};
  picture->GetDesc(&described);
  if (kept_band_ != nullptr) {
    D3D11_TEXTURE2D_DESC had{};
    kept_band_->GetDesc(&had);
    if (had.Width == width && had.Height == height && had.Format == described.Format) {
      return true;
    }
  }
  let_go_kept();
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = described.Format;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  ComPtr<ID3D11Texture2D> factor;
  bool made = device_->CreateTexture2D(&description, nullptr, kept_band_.GetAddressOf()) >= 0 &&
              device_->CreateShaderResourceView(kept_band_.Get(), nullptr, kept_view_.GetAddressOf()) >= 0;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.BindFlags =
      static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
  made = made && device_->CreateTexture2D(&description, nullptr, factor.GetAddressOf()) >= 0 &&
         device_->CreateRenderTargetView(factor.Get(), nullptr, factor_target_.GetAddressOf()) >= 0 &&
         device_->CreateShaderResourceView(factor.Get(), nullptr, factor_view_.GetAddressOf()) >= 0;
  if (!made) {
    let_go_kept();
  }
  return made;
}

// The cases drawn without the visualizer's light and that kept (with what lies under them); then what
// its light adds at each of their pixels; then lit, as drawn with it. The part they cover may reach past
// the band (a case seen tilted overhangs it): kept so if it stays clear of what is drawn again on its
// own each picture there - the visualizer and the bar (the times, drawn under the band, are drawn again
// in it after it: layout_c.cpp band).
bool CaseStyle::keep_band(std::span<const Drawn> cases, const video::layout::BandGeometry& geometry) {
  kept_ready_ = false;
  // The parts the cases cover, in whole pixels (a pixel more round: their smoothed edges): each case's
  // box on the picture (past its edge there is nothing to draw over), joined where they meet.
  constexpr float kJoinGap = 8.0F;  // pixels: parts this near drawn as one
  std::array<Box, kMostDrawn> seen{};
  for (std::size_t at = 0; at < cases.size(); ++at) {
    const Drawn& one = cases[at];
    const Box bounds = video::layout::case_bounds(*one.shape, one.spot.frame, one.pose);
    seen.at(at) = on_picture(Box{.left = std::floor(bounds.left) - 1.0F,
                                 .top = std::floor(bounds.top) - 1.0F,
                                 .right = std::ceil(bounds.right) + 1.0F,
                                 .bottom = std::ceil(bounds.bottom) + 1.0F});
  }
  const std::size_t count =
      video::layout::join_boxes(std::span(seen).first(cases.size()), kJoinGap, Relit::kMost);
  if (count == 0) {
    return false;
  }
  const Box visualiser = whole_of_box(geometry.visualiser);
  const Box bar = whole_of_box(geometry.bar);
  Box box = seen.front();
  for (std::size_t at = 0; at < count; ++at) {
    const Box& part = seen.at(at);
    const auto overlaps = [&part](const Box& other) {
      return !other.empty() && part.left < other.right && other.left < part.right &&
             part.top < other.bottom && other.top < part.bottom;
    };
    if (overlaps(visualiser)) {
      tell_unkept("the visualizer", part, visualiser);
      return false;
    }
    if (overlaps(bar)) {
      tell_unkept("the bar", part, bar);
      return false;
    }
    box = Box{.left = std::min(box.left, part.left),
              .top = std::min(box.top, part.top),
              .right = std::max(box.right, part.right),
              .bottom = std::max(box.bottom, part.bottom)};
  }
  const Box band = on_picture(whole_of(geometry));
  if (!ready_kept(box)) {
    return false;
  }
  ID3D11DeviceContext1& context = *context_.Get();
  glowing_ = false;
  for (const Drawn& one : cases) {
    draw_case(one, cases, false);
  }
  glowing_ = true;
  ComPtr<ID3D11Resource> output;
  output_->GetResource(output.GetAddressOf());
  kept_box_ = box;
  kept_part_count_ = count;
  for (std::size_t at = 0; at < count; ++at) {
    const Box& part = seen.at(at);
    kept_parts_.at(at) = part;
    const D3D11_BOX from{.left = static_cast<UINT>(part.left),
                         .top = static_cast<UINT>(part.top),
                         .front = 0,
                         .right = static_cast<UINT>(part.right),
                         .bottom = static_cast<UINT>(part.bottom),
                         .back = 1};
    context.CopySubresourceRegion(kept_band_.Get(), 0, static_cast<UINT>(part.left - box.left),
                                  static_cast<UINT>(part.top - box.top), 0, output.Get(), 0, &from);
  }
  constexpr std::array<float, 4> kNoLight{};
  context.ClearRenderTargetView(factor_target_.Get(), kNoLight.data());
  for (const Drawn& one : cases) {
    draw_case(one, cases, true);
  }
  kept_whole_ = band;
  kept_above_ = glow_above_;
  kept_ready_ = true;
  told_unkept_ = false;
  for (std::size_t at = 0; at < count; ++at) {
    draw_lit(kept_parts_.at(at));
  }
  return true;
}

// The cases into the picture - still and lit, so that the next pictures of the visualizer's light them
// again (relight).
void CaseStyle::draw_cases(std::span<const Drawn> cases, const video::layout::BandGeometry& geometry) {
  if (still_lit() && glowing_ && keep_band(cases, geometry)) {
    return;
  }
  let_go_kept();
  for (const Drawn& one : cases) {
    draw_case(one, cases, false);
  }
}

// The kept band and the visualizer's light times its factor at each pixel, into the picture
// (case_shaders.hlsl lit_ps): over `box`, one of its parts.
void CaseStyle::draw_lit(const Box& box) {
  ID3D11DeviceContext1& context = *context_.Get();
  const D3D11_VIEWPORT whole{.TopLeftX = 0.0F,
                             .TopLeftY = 0.0F,
                             .Width = output_width_,
                             .Height = output_height_,
                             .MinDepth = 0.0F,
                             .MaxDepth = 1.0F};
  context.OMSetRenderTargets(1, output_.GetAddressOf(), nullptr);
  context.RSSetViewports(1, &whole);
  context.RSSetState(plain_.Get());
  context.OMSetBlendState(nullptr, nullptr, D3D11_DEFAULT_SAMPLE_MASK);
  context.OMSetDepthStencilState(no_depth_.Get(), 0);
  context.IASetInputLayout(nullptr);
  context.IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  context.VSSetShader(place_vertex_.Get(), nullptr, 0);
  context.VSSetConstantBuffers(1, 1, place_constants_.GetAddressOf());
  context.PSSetConstantBuffers(1, 1, place_constants_.GetAddressOf());
  PlaceConstants place;
  place.rect = {box.left, box.top, box.right, box.bottom};
  place.target = {output_width_, output_height_, kept_box_.left, kept_box_.top};
  const Box& light = visual_light_.place;
  place.glow_at = {light.left, 1.0F / std::max(light.width(), 1.0F), 0.0F, 0.0F};
  write(context, *place_constants_.Get(), place);
  context.PSSetShader(lit_pixel_.Get(), nullptr, 0);
  const std::array<ID3D11ShaderResourceView*, 3> pictures{kept_view_.Get(), factor_view_.Get(),
                                                          glow_view_.Get()};
  context.PSSetShaderResources(0, static_cast<UINT>(pictures.size()), pictures.data());
  context.PSSetSamplers(0, 1, sampler_.GetAddressOf());
  context.Draw(4, 0);
  constexpr std::array<ID3D11ShaderResourceView*, 3> kNone{};
  context.PSSetShaderResources(0, static_cast<UINT>(kNone.size()), kNone.data());
}

// Why the still band lit by the visualizer is drawn whole for each of its pictures: told once, until it
// is kept again.
void CaseStyle::tell_unkept(const char* what, const Box& seen, const Box& other) {
  if (told_unkept_) {
    return;
  }
  told_unkept_ = true;
  VideoBoard::instance().add_event(std::format(
      "Band: lit by the visualizer, drawn whole each picture: its cases reach {} (cases {:.0f},{:.0f} to "
      "{:.0f},{:.0f}; it {:.0f},{:.0f} to {:.0f},{:.0f})",
      what, seen.left, seen.top, seen.right, seen.bottom, other.left, other.top, other.right, other.bottom));
}

void CaseStyle::let_go_kept() noexcept {
  kept_ready_ = false;
  kept_band_.Reset();
  kept_view_.Reset();
  factor_target_.Reset();
  factor_view_.Reset();
}

std::optional<CoverStyle::Relit> CaseStyle::relight(ID2D1DeviceContext& target,
                                                    const video::layout::BandGeometry& geometry, bool fill) {
  if (!kept_ready_ || !still_lit() || visual_light_.view == nullptr || output_ == nullptr ||
      surface_of(target) != output_surface_) {
    return std::nullopt;
  }
  const Box whole = whole_of(geometry);
  const Box band = on_picture(whole);
  const Box& light = visual_light_.place;
  // (Whole pixels both: compared as such.)
  const auto pixels = [](const Box& of) {
    return std::array<long, 4>{std::lround(of.left), std::lround(of.top), std::lround(of.right),
                               std::lround(of.bottom)};
  };
  if (pixels(band) != pixels(kept_whole_) ||
      ((light.top + light.bottom) < (whole.top + whole.bottom)) != kept_above_) {
    return std::nullopt;
  }
  // What Direct2D was asked to draw so far goes onto the card first.
  (void)target.Flush();
  lock_->Enter();
  ComPtr<ID3DDeviceContextState> before;
  context_->SwapDeviceContextState(state_.Get(), before.GetAddressOf());
  glow(whole);
  if (clock_ != nullptr) {
    clock_->mark(BandClock::Step::Shadows, nullptr);
  }
  ComPtr<ID3D11Resource> output;
  output_->GetResource(output.GetAddressOf());
  for (std::size_t at = 0; at < kept_part_count_; ++at) {
    const Box& part = kept_parts_.at(at);
    if (glowing_) {
      draw_lit(part);
    } else {  // (no light now: the band as kept)
      const D3D11_BOX from{.left = static_cast<UINT>(part.left - kept_box_.left),
                           .top = static_cast<UINT>(part.top - kept_box_.top),
                           .front = 0,
                           .right = static_cast<UINT>(part.right - kept_box_.left),
                           .bottom = static_cast<UINT>(part.bottom - kept_box_.top),
                           .back = 1};
      context_->CopySubresourceRegion(output.Get(), 0, static_cast<UINT>(part.left),
                                      static_cast<UINT>(part.top), 0, kept_band_.Get(), 0, &from);
    }
  }
  if (clock_ != nullptr) {
    clock_->mark(BandClock::Step::Cases, nullptr);
  }
  context_->SwapDeviceContextState(before.Get(), nullptr);
  lock_->Leave();
  Relit relit;
  relit.count = kept_part_count_;
  for (std::size_t at = 0; at < kept_part_count_; ++at) {
    const Box& kept = kept_parts_.at(at);
    const Box part{.left = kept.left / scale_,
                   .top = kept.top / scale_,
                   .right = kept.right / scale_,
                   .bottom = kept.bottom / scale_};
    relit.parts.at(at) = part;
    const Box& cover = geometry.cover;
    if (fill && part.left < cover.right && cover.left < part.right && part.top < cover.bottom &&
        cover.top < part.bottom) {  // (the current cover, flat, drawn after the cases: again where they were)
      target.PushAxisAlignedClip(D2D1::RectF(part.left, part.top, part.right, part.bottom),
                                 D2D1_ANTIALIAS_MODE_ALIASED);
      flat_.draw_current(target, geometry.cover, true);
      target.PopAxisAlignedClip();
    }
  }
  return relit;
}

// Which kept releases, and which thicknesses, are in the band now; one that has just left it
// starts its wait.
CaseStyle::Shown CaseStyle::mark_shown(std::span<const std::uint64_t> history,
                                       std::span<const std::uint64_t> next, bool current) {
  const Clock::time_point now = Clock::now();
  for (Kept& kept : kept_) {
    const bool shown = kept.key != 0 && (std::ranges::find(history, kept.key) != history.end() ||
                                         std::ranges::find(next, kept.key) != next.end());
    if (kept.shown && !shown) {
      kept.left_at = now;
    }
    kept.shown = shown;
  }
  Shown forms{};
  for (const std::uint64_t key : history) {
    forms.at(form_of(key)) = true;
  }
  for (const std::uint64_t key : next) {
    forms.at(form_of(key)) = true;
  }
  if (current) {
    forms.at(current_form_) = true;
  }
  for (std::size_t at = 0; at < forms_.size(); ++at) {
    Form& form = forms_.at(at);
    if (form.shown && !forms.at(at)) {
      form.left_at = now;
    }
    form.shown = forms.at(at);
  }
  return forms;
}

void CaseStyle::let_go_unused(Clock::time_point before) noexcept {
  flat_.let_go_unused(before);
  for (Kept& kept : kept_) {
    if (kept.key != 0 && !kept.shown && kept.left_at < before) {
      kept = Kept{};
    }
  }
  // A thickness no case has shown since `before`: its meshes (made again when one comes back).
  for (Form& form : forms_) {
    if (!form.shown && form.left_at < before) {
      form.grid_mesh = Mesh{};
      form.current_mesh = Mesh{};
    }
  }
}

}  // namespace foc::layout
