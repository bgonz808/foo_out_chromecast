// Layout C's covers as CD jewel cases (the 3D style): the case made in code from its measures
// (core/video/layout/jewel_case.h), drawn with Direct3D 11 on the encoder's own device - the picture's, never
// another card's - into the cast picture's band, Direct2D's text then drawn over it as for the flat style.
// Each case goes into a tile of its own with several samples a pixel (smooth edges), then into the picture
// over a soft drop shadow (case_shaders.hlsl, compiled when the component is built).
//
// Per release, made once on the picture's thread when the band hands it over: its cover as a
// texture, and its back inlay - both spines and the back's blurred tracklist, drawn with Direct2D
// (core/video/layout/inlay.h) for its own case. Let go a while after the release leaves the band.
// A case is as thick as its release's discs (core/video/layout/case_thickness.h: at most four
// thicknesses): each thickness's meshes and tiles are made when a case of it is first drawn, its
// meshes let go a while after none is shown. The tile is as large as the largest case drawn yet;
// the pipeline is made once. Drawing a frame makes nothing: the band's cases are drawn again only
// when the picture is drawn whole - or every picture, when Liveliness moves them.
#pragma once

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "component/video/layout/cover_style.h"
#include "component/video/layout/flat_style.h"
#include "component/video/layout/layout_choice.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/case_motion.h"
#include "core/video/layout/case_thickness.h"
#include "core/video/layout/case_view.h"
#include "core/video/layout/cover_stack.h"
#include "core/video/layout/inlay.h"
#include "core/video/layout/jewel_case.h"
#include "core/video/layout/spine.h"

namespace foc::layout {

class CaseStyle final : public CoverStyle {
 public:
  // On `device` (the picture's), as `look` says, for a band laid out as `geometry` on a canvas
  // whose units are `scale` pixels. `fill`: the current cover fills the middle - drawn flat there
  // (a case cannot take the middle's shape); the releases around it are still cases.
  CaseStyle(ID3D11Device& device, const CaseLook& look, const video::layout::BandGeometry& geometry,
            float scale, bool fill, const CoverLay& lay);

  void forget_target() noexcept override;
  void set_current(ID2D1DeviceContext& target, const CoverPixels& cover) override;
  void set_current_text(ID2D1DeviceContext& target, const video::layout::ReleaseText& text) override;
  void keep(ID2D1DeviceContext& target, std::uint64_t key, const CoverPixels& cover,
            const video::layout::ReleaseText* text) override;
  void draw(ID2D1DeviceContext& target, const video::layout::BandGeometry& geometry, bool fill,
            std::span<const std::uint64_t> history, std::span<const std::uint64_t> next,
            double seconds) override;
  void let_go_unused(Clock::time_point before) noexcept override;
  [[nodiscard]] bool moving() const noexcept override;

 private:
  // A release's (or the current one's) textures on the card.
  struct Textures {
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cover;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> inlay;
    video::layout::Box crop{.left = 0.0F, .top = 0.0F, .right = 1.0F, .bottom = 1.0F};  // the cover's square
  };
  struct Kept {
    Textures textures;
    Clock::time_point left_at;  // when it last left the band (shown: while it is in it)
    std::uint64_t key = 0;
    std::uint32_t form = 0;  // its case's thickness: forms_'s
    bool shown = false;
  };
  // Where a slot's case is seen - its frame, the print's square (pixels), its pose at rest -
  // worked out once, the same for every thickness.
  struct Spot {
    video::layout::CaseFrame frame;
    video::layout::Box slot;
    video::layout::CasePose rest;
  };
  // A mesh on the card: one for the grids' cases, one for the current (finer: it is larger).
  struct Mesh {
    Microsoft::WRL::ComPtr<ID3D11Buffer> vertices;
    Microsoft::WRL::ComPtr<ID3D11Buffer> indices;
    std::uint32_t lid_first = 0;
    std::uint32_t count = 0;
    std::uint32_t corner_steps = 0;
  };
  // The cases of one thickness (a release's discs' steps): their measures, their meshes, and the
  // tile each slot's case of it is drawn in (pixels). The tiles worked out and the meshes made
  // when such a case is first drawn; the meshes let go a while after none is shown.
  struct Form {
    std::array<video::layout::Box, video::layout::kMostSlots> history_tiles{};
    std::array<video::layout::Box, video::layout::kMostSlots> next_tiles{};
    video::layout::Box current_tile;
    video::layout::CaseShape shape;
    Mesh grid_mesh;
    Mesh current_mesh;          // (none while the current cover fills the middle: drawn flat)
    Clock::time_point left_at;  // when its last case left the band
    bool placed = false;        // the tiles worked out
    bool shown = false;         // a case of it is in the band
  };
  static constexpr std::size_t kKept = (2 * video::layout::kMostSlots) + 8;
  // Per thickness (forms_): a case of it is in the band.
  using Shown = std::array<bool, video::layout::kCaseThicknesses>;

  [[nodiscard]] bool ready_pipeline();
  [[nodiscard]] bool ready_target(ID2D1DeviceContext& target);
  [[nodiscard]] bool ready_form(Form& form);
  // The tile, at least as large as each case of the `shown` forms needs.
  [[nodiscard]] bool ready_tile(std::span<const bool> shown);
  [[nodiscard]] bool ready_text();
  [[nodiscard]] bool make_mesh(const video::layout::CaseShape& shape, Mesh& mesh, float side);
  [[nodiscard]] Kept* find(std::uint64_t key) noexcept;
  // The form of the release kept under `key`; the setting's own for one not kept.
  [[nodiscard]] std::uint32_t form_of(std::uint64_t key) noexcept;
  [[nodiscard]] Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cover_texture(const CoverPixels& cover);
  // `art`: the cover's edges for the spines' ground (Spine: Art), if known.
  [[nodiscard]] Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> inlay_texture(
      ID2D1DeviceContext& target, const video::layout::ReleaseText& text,
      const video::layout::CaseShape& shape, float side, const video::layout::SpineArt& art);
  void draw_inlay(ID2D1DeviceContext& target, const video::layout::InlayLayout& inlay,
                  const video::layout::ReleaseText& text, const video::layout::SpineArt& art);
  // One spine: its ground, then its parts along it as the reading way puts them.
  void draw_spine(ID2D1DeviceContext& target, const video::layout::InlayLayout& inlay,
                  const video::layout::Box& spine, float narrower, const video::layout::ReleaseText& text,
                  std::span<const std::uint32_t> strip, ID2D1SolidColorBrush& brush);
  // A cover's edges, when its spines' ground is the art (else unknown).
  [[nodiscard]] video::layout::SpineArt spine_art(const CoverPixels& cover,
                                                  const video::layout::Box& crop) const noexcept;
  // The kept releases and the thicknesses in the band now (`current`: with the current's case).
  [[nodiscard]] Shown mark_shown(std::span<const std::uint64_t> history, std::span<const std::uint64_t> next,
                                 bool current);
  // One case: into the tile, then into the picture over its shadow.
  void draw_case(const Spot& spot, const video::layout::CaseShape& shape, const video::layout::Box& tile,
                 const Mesh& mesh, const Textures& textures, const video::layout::CasePose& pose, float dim);

  // A slot's case (its `at`) for the release `key`: its spot moved and turned by its own scatter. A
  // tile widened to hold a case of a slot `side` wide wherever its scatter moves it.
  [[nodiscard]] Spot scattered(const Spot& spot, std::size_t at, std::uint64_t key) const noexcept;
  [[nodiscard]] video::layout::Box widened(const video::layout::Box& tile, float side) const noexcept;

  // Made at once: the places; each thickness's measures.
  CaseLook look_;
  std::array<Spot, video::layout::kMostSlots> history_spots_{};
  std::array<Spot, video::layout::kMostSlots> next_spots_{};
  Spot current_spot_{};
  video::layout::CasePose reach_;  // how far a case moves each way (Liveliness)
  // The stack (cover_stack.h): scattered, a release's case turns and moves this far more each way
  // (its tile holds it).
  video::layout::StackLook stack_;
  video::layout::CasePose scatter_reach_;
  std::array<Form, video::layout::kCaseThicknesses> forms_;
  float grid_side_ = 0.0F;  // a grid slot's side, pixels
  std::uint32_t slots_ = 0;
  std::uint32_t current_form_ = 0;  // the current release's case's thickness
  bool fill_ = false;

  // The card's: the pipeline (once), the tile (per target, grown for a thicker case), the textures.
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context_;
  Microsoft::WRL::ComPtr<ID3DDeviceContextState> state_;  // ours, swapped in while drawing
  Microsoft::WRL::ComPtr<ID3D10Multithread> lock_;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> case_vertex_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> case_pixel_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> lid_pixel_;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> place_vertex_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> tile_pixel_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> shadow_pixel_;
  Microsoft::WRL::ComPtr<ID3D11InputLayout> input_;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> solid_;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> plain_;  // setting tiles in: no culling, one sample
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_test_;  // the lid: tested, not written
  Microsoft::WRL::ComPtr<ID3D11DepthStencilState> no_depth_;
  Microsoft::WRL::ComPtr<ID3D11BlendState> over_;  // premultiplied
  Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> case_constants_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> place_constants_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> tile_target_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> tile_view_;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> tile_depth_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> output_;
  Microsoft::WRL::ComPtr<IDXGISurface> output_surface_;  // (compared only: the target drawn into)
  Microsoft::WRL::ComPtr<IDWriteFactory> text_factory_;
  Microsoft::WRL::ComPtr<IDWriteTextFormat> spine_format_;
  Microsoft::WRL::ComPtr<IDWriteTextFormat> row_format_;
  std::array<Kept, kKept> kept_;
  Textures current_;
  FlatStyle flat_;  // the current cover when it fills the middle
  // The current release's text and its cover's edges: its inlay drawn again when either arrives.
  video::layout::ReleaseText current_text_;
  video::layout::SpineArt current_art_;
  std::uint64_t current_text_key_ = 0;
  float output_width_ = 0.0F;
  float output_height_ = 0.0F;
  UINT tile_width_ = 0;  // the tile's, as made
  UINT tile_height_ = 0;
  std::uint32_t samples_ = 1;
  bool broken_ = false;  // the pipeline could not be made: the flat style draws instead
};

}  // namespace foc::layout
