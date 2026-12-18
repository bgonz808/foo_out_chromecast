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
#include <span>
#include <string>
#include <utility>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/case_motion.h"
#include "core/video/layout/case_thickness.h"
#include "core/video/layout/case_view.h"
#include "core/video/layout/contrast.h"
#include "core/video/layout/inlay.h"
#include "core/video/layout/jewel_case.h"
#include "core/video/layout/shadow_scale.h"
#include "core/video/layout/spine.h"

// Bytecode fxc made from case_shaders.hlsl when the component was built.
#include "jewel_case_ps.h"
#include "jewel_case_vs.h"
#include "jewel_lid_ps.h"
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
constexpr std::array<float, 3> kTowardLight{-0.2F, -0.45F,
                                            -0.87F};           // in front, above, a little left (y down)
constexpr std::array<float, 3> kBlank{0.165F, 0.18F, 0.224F};  // a print with no cover
constexpr std::array<float, 3> kBlackTray{0.022F, 0.023F, 0.027F};
constexpr float kThroughClearTray = 0.3F;  // the inlay's share seen through a clear tray's front
constexpr float kThroughBlackTray = 0.02F;
constexpr float kPaperGrey = 0.72F;   // an inlay not drawn
constexpr float kHistoryDim = 0.35F;  // the releases played before: further back in the picture
constexpr float kNextDim = 0.15F;
// The drop shadow, by a slot's side: its offset (right, down), softness, strength, corners.
constexpr float kShadowAcross = 0.035F;
constexpr float kShadowDown = 0.05F;
constexpr float kShadowSoft = 0.05F;
constexpr float kShadowStrength = 0.55F;
constexpr float kShadowInset = 0.01F;  // (its edge a little inside the case's outline: under the case)
constexpr float kShadowReach = 2.0F;   // the shadow's quad, past its box: softnesses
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
};
struct PlaceConstants {
  std::array<float, 4> rect{};
  std::array<float, 4> target{};
  std::array<float, 4> shade{};
  std::array<float, 2 * video::layout::CaseOutline::kMostPoints> outline{};  // two points a row
  std::array<float, 4>
      grid{};  // x: the picture's pixels to the shadows' buffer's; yz: its corner on the picture
};
constexpr std::size_t kRow = 16;
static_assert(sizeof(CaseConstants) % kRow == 0 && sizeof(PlaceConstants) % kRow == 0);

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
    : look_(look),
      reach_(video::layout::motion_reach(look.liveliness)),
      stack_(video::layout::stack_look(lay.overlap, lay.scatter, lay.askew, lay.perspective)),
      slots_(geometry.slots),
      fill_(fill),
      device_(&device),
      flat_(lay) {
  // Each thickness's measures: the setting's, and a step more for each pair of discs past two.
  for (std::uint32_t steps = 0; steps < forms_.size(); ++steps) {
    forms_.at(steps).shape.thickness =
        static_cast<float>(video::layout::case_thickness(look.thickness, steps)) / kTenths;
  }
  const float tilt = static_cast<float>(look.tilt) * video::layout::kRadiansPerDegree;
  // (A case's frame asks only its width: the same for every thickness.)
  const video::layout::CaseShape& shape = forms_.front().shape;
  const auto spot_for = [&shape](const Box& slot, const CasePose& rest) {
    return Spot{.frame = video::layout::case_frame(shape, slot), .slot = slot, .rest = rest};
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
  scale_ = scale;
  current_spot_ = spot_for(scaled(geometry.cover, scale), video::layout::rest_pose(tilt, false));
  broken_ = !ready_pipeline();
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

video::layout::Box CaseStyle::widened(const video::layout::Box& tile, float side) const noexcept {
  const float across = std::ceil(stack_.scatter * video::layout::kScatterAcross * side);
  const float down = std::ceil(stack_.scatter * video::layout::kScatterDown * side);
  return video::layout::Box{.left = tile.left - across,
                            .top = tile.top - down,
                            .right = tile.right + across,
                            .bottom = tile.bottom + down};
}

bool CaseStyle::moving() const noexcept {
  return !broken_ && look_.liveliness != video::layout::Liveliness::Off;
}

std::uint32_t CaseStyle::finest_shadow_scale() const noexcept {
  // The smallest case's: its shadow's edge fades over its softness on each side of the edge.
  constexpr float kFadeSides = 2.0F;
  const float side = slots_ > 0 ? grid_side_ : current_spot_.slot.width();
  return video::layout::ShadowScale::finest_for(kFadeSides * kShadowSoft * side);
}

bool CaseStyle::moving_over(const Box& pixels) const noexcept {
  if (!moving()) {
    return false;
  }
  // Any tile a case may be drawn in (it holds the case in every pose), and past it as far as the case's
  // shadow falls: moved down and right, softened all round (its slot's side the measure).
  const auto reaches = [&pixels](const Box& tile, float side) {
    const float soft = side * kShadowSoft * kShadowReach;
    const Box shade{.left = tile.left + std::min(0.0F, (side * kShadowAcross) - soft),
                    .top = tile.top + std::min(0.0F, (side * kShadowDown) - soft),
                    .right = tile.right + (side * kShadowAcross) + soft,
                    .bottom = tile.bottom + (side * kShadowDown) + soft};
    return !tile.empty() && shade.left < pixels.right && pixels.left < shade.right &&
           shade.top < pixels.bottom && pixels.top < shade.bottom;
  };
  const std::uint32_t slots = std::min(slots_, video::layout::kMostSlots);
  const float current = current_spot_.slot.width();
  return std::ranges::any_of(forms_, [&](const Form& form) {
    const auto in_grid = [&](const Box& tile) { return reaches(tile, grid_side_); };
    return form.placed && (std::ranges::any_of(std::span(form.history_tiles).first(slots), in_grid) ||
                           std::ranges::any_of(std::span(form.next_tiles).first(slots), in_grid) ||
                           (!fill_ && reaches(form.current_tile, current)));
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
  if (device_->CreateVertexShader(case_vertex.data(), case_vertex.size(), nullptr,
                                  case_vertex_.GetAddressOf()) < 0 ||
      device_->CreateVertexShader(place_vertex.data(), place_vertex.size(), nullptr,
                                  place_vertex_.GetAddressOf()) < 0 ||
      !pixel(kCasePixelShader, case_pixel_) || !pixel(kLidShader, lid_pixel_) ||
      !pixel(kShadowShader, shadow_pixel_) || !pixel(kShadesShader, shades_pixel_) ||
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
  ComPtr<ID2D1Image> image;
  target.GetTarget(image.GetAddressOf());
  ComPtr<ID2D1Bitmap1> bitmap;
  ComPtr<IDXGISurface> surface;
  if (image == nullptr || image.As(&bitmap) < 0 || bitmap->GetSurface(surface.GetAddressOf()) < 0) {
    return false;
  }
  if (surface == output_surface_ && output_ != nullptr) {
    return true;
  }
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
      const CasePose reach{.turn = reach_.turn + scatter_reach_.turn,
                           .tip = reach_.tip + scatter_reach_.tip,
                           .roll = reach_.roll + scatter_reach_.roll};
      form.history_tiles.at(at) = widened(
          video::layout::case_tile(form.shape, before.frame, before.rest, reach), before.slot.width());
      form.next_tiles.at(at) =
          widened(video::layout::case_tile(form.shape, after.frame, after.rest, reach), after.slot.width());
    }
    if (!fill_) {
      form.current_tile =
          video::layout::case_tile(form.shape, current_spot_.frame, current_spot_.rest, reach_);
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
  const UINT width = std::max<UINT>(static_cast<UINT>(widest), 1);
  const UINT height = std::max<UINT>(static_cast<UINT>(tallest), 1);
  if (tile_target_ != nullptr && width <= tile_width_ && height <= tile_height_) {
    return true;
  }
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
  return true;
}

void CaseStyle::forget_target() noexcept {
  for (Kept& kept : kept_) {
    kept = Kept{};
  }
  current_ = Textures{};
  current_text_key_ = 0;
  output_.Reset();
  output_surface_.Reset();
  tile_target_.Reset();
  tile_view_.Reset();
  tile_depth_.Reset();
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

video::layout::SpineArt CaseStyle::spine_art(const CoverPixels& cover, const Box& crop) const noexcept {
  video::layout::SpineArt art;
  if (look_.spine_ground == video::layout::SpineGround::Art) {
    video::layout::make_spine_art(std::as_bytes(std::span(cover.pixels)), cover.width, cover.height, crop,
                                  art);
  }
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
  current_.cover = cover_texture(cover);
  current_.crop = video::layout::fill_crop(Box{.left = 0.0F, .top = 0.0F, .right = 1.0F, .bottom = 1.0F},
                                           static_cast<float>(cover.width), static_cast<float>(cover.height));
  // (Its text came first: its inlay drawn again, its spines from this cover.)
  current_art_ = spine_art(cover, current_.crop);
  if (current_text_key_ != 0 && current_art_.known) {
    current_.inlay = inlay_texture(target, current_text_, forms_.at(current_form_).shape,
                                   current_spot_.slot.width(), current_art_);
  }
}

void CaseStyle::set_current_text(ID2D1DeviceContext& target, const video::layout::ReleaseText& text) {
  const std::uint64_t key = video::layout::release_text_key(text);
  if (fill_ || broken_ || key == current_text_key_) {
    return;
  }
  current_text_key_ = key;
  // Its case as thick as its discs (drawn so from the next picture), its inlay laid out for it.
  current_form_ = std::min(video::layout::disc_steps(text.discs), video::layout::kMostDiscSteps);
  current_text_ = text;
  current_.inlay =
      inlay_texture(target, text, forms_.at(current_form_).shape, current_spot_.slot.width(), current_art_);
}

void CaseStyle::keep(ID2D1DeviceContext& target, std::uint64_t key, const CoverPixels& cover,
                     const video::layout::ReleaseText* text) {
  if (broken_) {
    flat_.keep(target, key, cover, text);
    return;
  }
  if (key == 0 || find(key) != nullptr) {
    return;
  }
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
  const std::uint32_t form =
      text != nullptr ? std::min(video::layout::disc_steps(text->discs), video::layout::kMostDiscSteps) : 0;
  const Box crop =
      video::layout::fill_crop(Box{.left = 0.0F, .top = 0.0F, .right = 1.0F, .bottom = 1.0F},
                               static_cast<float>(cover.width), static_cast<float>(cover.height));
  *place =
      Kept{.textures = Textures{.cover = cover_texture(cover),
                                .inlay = text != nullptr ? inlay_texture(target, *text, forms_.at(form).shape,
                                                                         grid_side_, spine_art(cover, crop))
                                                         : nullptr,
                                .crop = crop},
           .left_at = Clock::now(),
           .key = key,
           .form = form,
           .shown = false};
}

void CaseStyle::draw_case(const Drawn& drawn) {
  ID3D11DeviceContext1& context = *context_.Get();
  const video::layout::CaseShape& shape = *drawn.shape;
  const Textures& textures = *drawn.textures;
  const Box& tile = drawn.tile;
  const video::layout::CaseMatrices matrices =
      video::layout::case_matrices(shape, drawn.spot.frame, drawn.pose, tile);
  const float length = std::hypot(kTowardLight[0], kTowardLight[1], kTowardLight[2]);
  CaseConstants constants;
  constants.to_clip = matrices.to_clip;
  constants.to_view = matrices.to_view;
  constants.light = {kTowardLight[0] / length, kTowardLight[1] / length, kTowardLight[2] / length, kAmbient};
  constants.tint = kTint;
  constants.finish = {static_cast<float>(look_.gloss) / kPercent, kShininess, shape.rib_pitch,
                      shape.rib_depth};
  constants.print_crop = {textures.crop.left, textures.crop.top, textures.crop.width(),
                          textures.crop.height()};
  constants.look = {drawn.dim, textures.cover != nullptr ? 1.0F : 0.0F,
                    textures.inlay != nullptr ? 1.0F : 0.0F, 0.0F};
  constants.blank = {kBlank[0], kBlank[1], kBlank[2], kPaperGrey};
  const bool black = look_.tray == video::layout::CaseTray::Black;
  constants.tray = {black ? kBlackTray[0] : kTint[0], black ? kBlackTray[1] : kTint[1],
                    black ? kBlackTray[2] : kTint[2], video::layout::tray_from(shape)};
  constants.tray_seen = {black ? kThroughBlackTray : kThroughClearTray, 0.0F, 0.0F, 0.0F};
  write(context, *case_constants_.Get(), constants);

  // Into the tile: cleared, the case's solid parts, then its clear lid over them.
  const D3D11_VIEWPORT in_tile{.TopLeftX = 0.0F,
                               .TopLeftY = 0.0F,
                               .Width = tile.width(),
                               .Height = tile.height(),
                               .MinDepth = 0.0F,
                               .MaxDepth = 1.0F};
  constexpr std::array<float, 4> kClear{0.0F, 0.0F, 0.0F, 0.0F};
  context.OMSetRenderTargets(1, tile_target_.GetAddressOf(), tile_depth_.Get());
  context.RSSetViewports(1, &in_tile);
  context.ClearRenderTargetView(tile_target_.Get(), kClear.data());
  context.ClearDepthStencilView(tile_depth_.Get(), D3D11_CLEAR_DEPTH, 1.0F, 0);
  constexpr UINT kStride = sizeof(video::layout::CaseVertex);
  constexpr UINT kOffset = 0;
  context.IASetInputLayout(input_.Get());
  context.IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context.IASetVertexBuffers(0, 1, drawn.mesh->vertices.GetAddressOf(), &kStride, &kOffset);
  context.IASetIndexBuffer(drawn.mesh->indices.Get(), DXGI_FORMAT_R16_UINT, 0);
  context.VSSetShader(case_vertex_.Get(), nullptr, 0);
  context.VSSetConstantBuffers(0, 1, case_constants_.GetAddressOf());
  context.PSSetConstantBuffers(0, 1, case_constants_.GetAddressOf());
  const std::array<ID3D11ShaderResourceView*, 2> pictures{textures.cover.Get(), textures.inlay.Get()};
  context.PSSetShaderResources(0, static_cast<UINT>(pictures.size()), pictures.data());
  context.PSSetSamplers(0, 1, sampler_.GetAddressOf());
  context.RSSetState(solid_.Get());
  context.OMSetBlendState(nullptr, nullptr, D3D11_DEFAULT_SAMPLE_MASK);
  context.OMSetDepthStencilState(depth_.Get(), 0);
  context.PSSetShader(case_pixel_.Get(), nullptr, 0);
  context.DrawIndexed(drawn.mesh->lid_first, 0, 0);
  context.PSSetShader(lid_pixel_.Get(), nullptr, 0);
  context.OMSetBlendState(over_.Get(), nullptr, D3D11_DEFAULT_SAMPLE_MASK);
  context.OMSetDepthStencilState(depth_test_.Get(), 0);
  context.DrawIndexed(drawn.mesh->count - drawn.mesh->lid_first, drawn.mesh->lid_first, 0);

  // Into the picture: the tile's samples over what lies there.
  const D3D11_VIEWPORT whole{.TopLeftX = 0.0F,
                             .TopLeftY = 0.0F,
                             .Width = output_width_,
                             .Height = output_height_,
                             .MinDepth = 0.0F,
                             .MaxDepth = 1.0F};
  const std::array<ID3D11ShaderResourceView*, 2> none{nullptr, nullptr};
  context.PSSetShaderResources(0, static_cast<UINT>(none.size()), none.data());
  context.OMSetRenderTargets(1, output_.GetAddressOf(), nullptr);
  context.RSSetViewports(1, &whole);
  context.RSSetState(plain_.Get());
  context.OMSetDepthStencilState(no_depth_.Get(), 0);
  context.IASetInputLayout(nullptr);
  context.IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  context.VSSetShader(place_vertex_.Get(), nullptr, 0);
  context.VSSetConstantBuffers(1, 1, place_constants_.GetAddressOf());
  context.PSSetConstantBuffers(1, 1, place_constants_.GetAddressOf());
  PlaceConstants place;
  place.rect = {tile.left, tile.top, tile.right, tile.bottom};
  place.target = {output_width_, output_height_, tile.left, tile.top};
  write(context, *place_constants_.Get(), place);
  context.PSSetShader(tile_pixel_.Get(), nullptr, 0);
  context.PSSetShaderResources(0, 1, tile_view_.GetAddressOf());
  context.Draw(4, 0);
  context.PSSetShaderResources(0, 1, none.data());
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
  if (drawn.empty() || band.empty() || !ready_shades(band)) {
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
  constexpr std::size_t kLeastOutline = 3;
  Box shaded{
      .left = band.right, .top = band.bottom, .right = band.left, .bottom = band.top};  // (all of them)
  for (const Drawn& one : drawn) {
    // The case's outline as seen in this pose, moved down and right, softened.
    const float side = one.spot.slot.width();
    const float soft = side * kShadowSoft;
    const video::layout::CaseOutline outline =
        video::layout::case_outline(*one.shape, one.spot.frame, one.pose);
    if (outline.count < kLeastOutline) {
      continue;
    }
    PlaceConstants place;
    Box shadow{.left = output_width_, .top = output_height_, .right = 0.0F, .bottom = 0.0F};
    for (std::size_t at = 0; at < outline.count; ++at) {
      const float across = outline.points.at(at).x + (side * kShadowAcross);
      const float down = outline.points.at(at).y + (side * kShadowDown);
      place.outline.at(2 * at) = across;
      place.outline.at((2 * at) + 1) = down;
      shadow = Box{.left = std::min(shadow.left, across),
                   .top = std::min(shadow.top, down),
                   .right = std::max(shadow.right, across),
                   .bottom = std::max(shadow.bottom, down)};
    }
    const float reach = soft * kShadowReach;
    shaded = Box{.left = std::min(shaded.left, shadow.left - reach),
                 .top = std::min(shaded.top, shadow.top - reach),
                 .right = std::max(shaded.right, shadow.right + reach),
                 .bottom = std::max(shaded.bottom, shadow.bottom + reach)};
    place.rect = {shadow.left - reach - band.left, shadow.top - reach - band.top,
                  shadow.right + reach - band.left, shadow.bottom + reach - band.top};
    place.target = {static_cast<float>(shades_width_) * scale, static_cast<float>(shades_height_) * scale,
                    0.0F, 0.0F};
    place.shade = {soft, kShadowStrength * (1.0F - one.dim), side * kShadowInset,
                   static_cast<float>(outline.count)};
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
  if (broken_) {
    flat_.draw(target, geometry, fill, history, next, seconds);
    return;
  }
  const auto history_slots =
      std::min<std::size_t>({history.size(), std::size_t{slots_}, history_spots_.size()});
  const auto next_slots = std::min<std::size_t>({next.size(), std::size_t{slots_}, next_spots_.size()});
  const bool current_case = !fill && !fill_;
  const Shown shown = mark_shown(history.first(history_slots), next.first(next_slots), current_case);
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
                               .dim = dim};
  };
  for (std::size_t at = history_slots; at-- > 0;) {
    const Kept* kept = find(history[at]);
    const Form& form = forms_.at(kept != nullptr ? kept->form : 0);
    const Spot spot = scattered(history_spots_.at(at), at, history[at]);
    add(spot, form, form.history_tiles.at(at), form.grid_mesh, kept != nullptr ? kept->textures : empty,
        video::layout::case_pose(spot.rest, liveliness, static_cast<std::uint32_t>(at), seconds),
        kHistoryDim);
  }
  for (std::size_t at = next_slots; at-- > 0;) {
    const Kept* kept = find(next[at]);
    const Form& form = forms_.at(kept != nullptr ? kept->form : 0);
    const Spot spot = scattered(next_spots_.at(at), at, next[at]);
    add(spot, form, form.next_tiles.at(at), form.grid_mesh, kept != nullptr ? kept->textures : empty,
        video::layout::case_pose(spot.rest, liveliness,
                                 video::layout::kMostSlots + static_cast<std::uint32_t>(at), seconds),
        kNextDim);
  }
  if (current_case) {
    const Form& form = forms_.at(current_form_);
    add(current_spot_, form, form.current_tile, form.current_mesh, current_,
        video::layout::case_pose(current_spot_.rest, liveliness, kCurrentPhase, seconds), 0.0F);
  }
  const std::span<const Drawn> cases = std::span(drawn_).first(count);
  // The band's whole pixels: the shadows stay in it.
  const Box band = scaled(geometry.band, scale_);
  const Box whole{.left = std::floor(band.left),
                  .top = std::floor(band.top),
                  .right = std::ceil(band.right),
                  .bottom = std::ceil(band.bottom)};
  // What Direct2D was asked to draw so far (the backdrop) goes onto the card first.
  (void)target.Flush();
  lock_->Enter();
  ComPtr<ID3DDeviceContextState> before;
  context_->SwapDeviceContextState(state_.Get(), before.GetAddressOf());
  draw_shadows(cases, whole);
  if (clock_ != nullptr) {
    clock_->mark(BandClock::Step::Shadows, nullptr);
  }
  for (const Drawn& one : cases) {
    draw_case(one);
  }
  if (clock_ != nullptr) {
    clock_->mark(BandClock::Step::Cases, nullptr);
  }
  context_->SwapDeviceContextState(before.Get(), nullptr);
  lock_->Leave();
  if (fill) {
    flat_.draw_current(target, geometry.cover, true);
  }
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
