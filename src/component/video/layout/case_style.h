// Layout C's covers as CD jewel cases (the 3D style; docs/video-backlog.md, "Layout C's 3D
// style"): the case made in code from its measures (core/video/layout/jewel_case.h), drawn with
// Direct3D 11 on the encoder's own device - the picture's, never another card's - into the cast
// picture's band, Direct2D's text then drawn over it as for the flat style. Each case goes into a
// tile of its own with several samples a pixel (smooth edges), then into the picture over a soft
// drop shadow (case_shaders.hlsl, compiled when the component is built).
//
// Per release, made once on the picture's thread when the band hands it over: its cover as a
// texture, and its back inlay - both spines and the back's blurred tracklist, drawn with Direct2D
// (core/video/layout/inlay.h). Let go a while after the release leaves the band. The meshes, the
// tile and the pipeline are made once. Drawing a frame makes nothing: the band's cases are drawn
// again only when the picture is drawn whole - or every picture, when Liveliness moves them.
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
#include "core/video/layout/case_view.h"
#include "core/video/layout/inlay.h"
#include "core/video/layout/jewel_case.h"

namespace foc::layout {

class CaseStyle final : public CoverStyle {
 public:
  // On `device` (the picture's), as `look` says, for a band laid out as `geometry` on a canvas
  // whose units are `scale` pixels. `fill`: the current cover fills the middle - drawn flat there
  // (a case cannot take the middle's shape); the releases around it are still cases.
  CaseStyle(ID3D11Device& device, const CaseLook& look, const video::layout::BandGeometry& geometry,
            float scale, bool fill);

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
    bool shown = false;
  };
  // Where a case is seen - its frame, and the tile it is drawn in (pixels) - worked out once.
  struct Placed {
    video::layout::CaseFrame frame;
    video::layout::Box tile;
    video::layout::Box slot;  // the print's square (pixels)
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
  static constexpr std::size_t kKept = (2 * video::layout::kMostSlots) + 8;

  [[nodiscard]] bool ready_pipeline();
  [[nodiscard]] bool ready_target(ID2D1DeviceContext& target);
  [[nodiscard]] bool ready_text();
  [[nodiscard]] bool make_mesh(Mesh& mesh, float side);
  [[nodiscard]] Kept* find(std::uint64_t key) noexcept;
  [[nodiscard]] Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cover_texture(const CoverPixels& cover);
  [[nodiscard]] Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> inlay_texture(
      ID2D1DeviceContext& target, const video::layout::ReleaseText& text, float side);
  void draw_inlay(ID2D1DeviceContext& target, const video::layout::InlayLayout& inlay,
                  const video::layout::ReleaseText& text);
  // One case: into the tile, then into the picture over its shadow.
  void draw_case(const Placed& placed, const Mesh& mesh, const Textures& textures,
                 const video::layout::CasePose& pose, float dim);

  // Made at once: the measures and places.
  video::layout::CaseShape shape_;
  CaseLook look_;
  std::array<Placed, video::layout::kMostSlots> history_places_{};
  std::array<Placed, video::layout::kMostSlots> next_places_{};
  Placed current_place_{};
  float grid_side_ = 0.0F;  // a grid slot's side, pixels
  std::uint32_t slots_ = 0;
  bool fill_ = false;

  // The card's: the pipeline (once), the meshes and the tile (once per target), the textures.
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
  Mesh grid_mesh_;
  Mesh current_mesh_;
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
  std::uint64_t current_text_key_ = 0;
  float output_width_ = 0.0F;
  float output_height_ = 0.0F;
  std::uint32_t samples_ = 1;
  bool broken_ = false;  // the pipeline could not be made: the flat style draws instead
};

}  // namespace foc::layout
