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
#include <memory>
#include <span>

#include "component/video/layout/cover_style.h"
#include "component/video/layout/flat_style.h"
#include "component/video/layout/layout_choice.h"
#include "core/attributes.h"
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
            const std::shared_ptr<const video::layout::ReleaseText>& text) override;
  void retune(ID2D1DeviceContext& target, const CaseLook& look, const video::layout::BandGeometry& geometry,
              float scale, bool fill, const CoverLay& lay) override;
  void draw(ID2D1DeviceContext& target, const video::layout::BandGeometry& geometry, bool fill,
            std::span<const std::uint64_t> history, std::span<const std::uint64_t> next,
            double seconds) override;
  void let_go_unused(Clock::time_point before) noexcept override;
  [[nodiscard]] bool moving() const noexcept override;
  [[nodiscard]] bool moving_over(const video::layout::Box& pixels) const noexcept override;
  [[nodiscard]] video::layout::Box reach() const noexcept override { return lie_; }
  void set_clock(BandClock* clock) noexcept override { clock_ = clock; }
  // (Soft as they are, a coarser buffer looks the same and costs the card a quarter (2) or a sixteenth.)
  void set_shadow_scale(std::uint32_t scale) noexcept override {
    kept_ready_ = kept_ready_ && scale == shadow_scale_;  // (drawn whole again at the new scale)
    shadow_scale_ = scale;
  }
  void set_ground_share(float share) noexcept override {
    kept_ready_ = kept_ready_ && !(share < ground_share_) &&
                  !(share > ground_share_);  // (drawn whole again, its shadows as strong)
    ground_share_ = share;
    flat_.set_ground_share(share);
  }
  void set_surround(const video::layout::Surround& surround) noexcept override {
    surround_ = surround;
    kept_ready_ = false;
  }
  void set_visual_light(const VisualLight& light) noexcept override { visual_light_ = light; }
  [[nodiscard]] bool lit_by_visual() const noexcept override {
    return visual_light_.view != nullptr && glow_target_ != nullptr && lights();
  }
  [[nodiscard]] std::uint32_t finest_shadow_scale() const noexcept override;
  [[nodiscard]] std::optional<Relit> relight(ID2D1DeviceContext& target,
                                             const video::layout::BandGeometry& geometry, bool fill) override;
  // Whether the visualizer lights the cases, as chosen (and while they move, if so chosen).
  [[nodiscard]] bool lights() const noexcept {
    return !broken_ && video::layout::visual_lights(look_.visual_light, look_.liveliness);
  }

 private:
  // A release's (or the current one's) textures on the card.
  struct Textures {
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cover;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> inlay;
    video::layout::Box crop{.left = 0.0F, .top = 0.0F, .right = 1.0F, .bottom = 1.0F};  // the cover's square
  };
  // A release kept for the slots: its textures, and what they were made from - its text and its
  // cover's edges, for an inlay drawn again (the layout changed in place: retune); its cover's size.
  struct Kept {
    Textures textures;
    std::shared_ptr<const video::layout::ReleaseText> text;  // (none: not asked for)
    video::layout::SpineArt art;
    Clock::time_point left_at;  // when it last left the band (shown: while it is in it)
    std::uint64_t key = 0;
    std::uint32_t form = 0;  // its case's thickness: forms_'s
    std::uint32_t width = 0;
    std::uint32_t height = 0;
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
    // Where each slot's case's shadow may fall, softened (shade_reach).
    std::array<video::layout::Box, video::layout::kMostSlots> history_shades{};
    std::array<video::layout::Box, video::layout::kMostSlots> next_shades{};
    video::layout::Box current_shade;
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
  // A cover's edges, for its spines' ground when that is the art (made whatever the ground: the look
  // may change in place).
  [[nodiscard]] static video::layout::SpineArt spine_art(const CoverPixels& cover,
                                                         const video::layout::Box& crop) noexcept;
  // A release kept already, given again: its cover made again at another size, its inlay for other text.
  void rekeep(ID2D1DeviceContext& target, Kept& known, const CoverPixels& cover,
              const std::shared_ptr<const video::layout::ReleaseText>& text);
  // The places, the stack and each thickness's measures, from the look, the geometry and the lay.
  void place(const video::layout::BandGeometry& geometry, float scale, const CoverLay& lay);
  // The kept releases and the thicknesses in the band now (`current`: with the current's case).
  [[nodiscard]] Shown mark_shown(std::span<const std::uint64_t> history, std::span<const std::uint64_t> next,
                                 bool current);
  // A case to draw this picture: where, as what, posed how, dimmed how much.
  struct Drawn {
    Spot spot;
    video::layout::CasePose pose;
    video::layout::Box tile;
    const video::layout::CaseShape* shape = nullptr;
    const Mesh* mesh = nullptr;
    const Textures* textures = nullptr;
    float dim = 0.0F;
    video::layout::CaseShadow fallen;  // its shadow on the wall, and its box (case_view.h)
    // The nearest cases whose tiles reach into its own (their places among the drawn): their shadows
    // and the sky they hide fall on it.
    static constexpr std::size_t kMostNear = 2;
    std::array<std::uint8_t, kMostNear> neighbors{};
    std::uint8_t neighbor_count = 0;
    // The cases drawn after it that lie over it (their places among the drawn): what they cover of
    // it is not lit.
    std::array<std::uint8_t, kMostNear> over{};
    std::uint8_t over_count = 0;
  };
  static constexpr std::size_t kMostDrawn = (2 * video::layout::kMostSlots) + 1;
  // This picture's cases: their releases and thicknesses (what the room and the moves are found for).
  struct RoomFor {
    std::array<std::uint64_t, kMostDrawn> keys{};
    std::array<std::uint32_t, kMostDrawn> forms{};
    std::array<bool, kMostDrawn> facing{};  // (the sides' cases facing out: face_out.h)
    std::size_t history = 0;
    std::size_t next = 0;
    bool current = false;
    bool operator==(const RoomFor&) const = default;
  };
  // Each side's cases along their rows (case_spacing.h): moved from its slot, or turned to face out
  // (face_out.h) - how far outward (pixels), where it is seen there, its tile and where its shadow may
  // fall. Worked out again when the cases change (moved_for_); one neither, its slot's spot and its
  // form's tile serve.
  struct Moved {
    bool moved = false;
    float by = 0.0F;
    Spot spot;
    video::layout::Box tile;
    video::layout::Box shade;
  };

  // Every case's shadow, onto the backdrop alone (under all the cases: a case beside another in the
  // same row casts next to nothing on it), gathered at 1/shadow_scale_ of the band's pixels each way,
  // then laid over the band once. `band`: the band's whole pixels.
  void draw_shadows(std::span<const Drawn> drawn, const video::layout::Box& band);
  [[nodiscard]] bool ready_shades(const video::layout::Box& band);
  // The visualizer's light on the band: the strip of its picture nearest it, averaged across it.
  void glow(const video::layout::Box& band);
  // One case: into the tile, then into the picture - or, `factor`, its visualizer's light's factor
  // alone into the kept band's (keep_band).
  void draw_case(const Drawn& drawn, std::span<const Drawn> drawn_all, bool factor);
  // draw_case's steps: the cases over it into the depth, the mesh set, the neighbors' light at half
  // size, the case into its tile, the tile into the picture.
  void draw_covers(std::size_t covers);
  void set_mesh(const Drawn& drawn);
  void draw_near_half(const Drawn& drawn, std::size_t covers);
  void draw_into_tile(const Drawn& drawn, std::size_t covers, bool halved);
  void lay_tile(const video::layout::Box& tile, bool factor);
  // Each drawn case's shadow and box, and its nearest neighbors.
  static void find_near(std::span<Drawn> drawn) noexcept;

  // A slot's case (its `at`) for the release `key`: its spot moved and turned by its own scatter. A
  // tile widened to hold a case of a slot `side` wide wherever its scatter moves it.
  [[nodiscard]] Spot scattered(const Spot& spot, std::size_t at, std::uint64_t key) const noexcept;
  [[nodiscard]] video::layout::Box widened(const video::layout::Box& tile, float side) const noexcept;
  // Each case's share of its motion (history_share_, next_share_, current_share_, moves_) for this
  // picture's cases: the stack's, then the room its neighbors leave it in every pose - found again only
  // when a release or its thickness in a place changes.
  void make_room(std::span<const std::uint64_t> history, std::span<const std::uint64_t> next, bool current);
  // This picture's cases (their releases and thicknesses), as the room and the moves are kept for.
  [[nodiscard]] RoomFor cases_for(std::span<const std::uint64_t> history, std::span<const std::uint64_t> next,
                                  bool current) noexcept;
  // Each side's cases moved along their rows as their thicknesses need (history_moved_, next_moved_) -
  // found again only when a release or its thickness in a place changes. One side's: `outward`, +1
  // rightward, -1 leftward.
  void move_along(std::span<const std::uint64_t> history, std::span<const std::uint64_t> next);
  void move_side(std::span<const std::uint64_t> side, std::span<const Spot> spots, float outward,
                 std::span<Moved> moved);
  // A side case's tile this picture: its own where it moved, or its slot's for its form (`slot`).
  [[nodiscard]] static const video::layout::Box& side_tile(
      const Moved& moved FOC_LIFETIMEBOUND, const video::layout::Box& slot FOC_LIFETIMEBOUND) noexcept {
    return moved.moved ? moved.tile : slot;
  }
  // A side case's spot this picture: moved along its row, or its slot's own.
  [[nodiscard]] static const Spot& side_spot(const Moved& moved FOC_LIFETIMEBOUND,
                                             const Spot& slot FOC_LIFETIMEBOUND) noexcept {
    return moved.moved ? moved.spot : slot;
  }
  // Whether the release `key`'s case faces out: at Shelf, as Face out says, its condition's word kept
  // with its text.
  [[nodiscard]] bool facing_of(std::uint64_t key) noexcept;
  // How far a side case may move each way (the stack's share of its motion, and its scatter), and the
  // tile that holds it there.
  [[nodiscard]] video::layout::CasePose grid_reach() const noexcept;
  [[nodiscard]] video::layout::Box grid_tile(const video::layout::CaseShape& shape,
                                             const Spot& spot) const noexcept;
  // Where the shadow of `spot`'s case may fall as it moves at most `reach` each way, softened.
  [[nodiscard]] static video::layout::Box shade_reach(const video::layout::CaseShape& shape, const Spot& spot,
                                                      const video::layout::CasePose& reach) noexcept;

  // Made at once: the places; each thickness's measures.
  CaseLook look_;
  std::array<Spot, video::layout::kMostSlots> history_spots_{};
  std::array<Spot, video::layout::kMostSlots> next_spots_{};
  Spot current_spot_{};
  video::layout::CasePose reach_;  // how far a case moves each way (Liveliness)
  // The share of that each slot's case takes, and the current's: the stack's (stack_motion) and the
  // room its neighbors leave it (case_room.h); whether any case moves at all. Worked out again when the
  // cases change (room_for_).
  std::array<float, video::layout::kMostSlots> history_share_{};
  std::array<float, video::layout::kMostSlots> next_share_{};
  float current_share_ = 0.0F;
  bool moves_ = false;
  RoomFor room_for_;
  bool room_found_ = false;
  std::array<Moved, video::layout::kMostSlots> history_moved_{};
  std::array<Moved, video::layout::kMostSlots> next_moved_{};
  RoomFor moved_for_;
  bool moved_found_ = false;
  float grid_pitch_ = 0.0F;       // from one column to the next, millimetres
  video::layout::CaseEye eye_{};  // the camera all the cases are seen from
  float tilt_ = 0.0F;             // a facing case's turn (radians: the Tilt setting's)
  std::uint32_t rows_ = 1;
  bool shelf_ = false;  // Overlap at Shelf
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
  Microsoft::WRL::ComPtr<ID3D11VertexShader> cover_vertex_;  // the cases over one, into its depth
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
  // The neighbors' light and sky at half the tile's size (one sample a pixel), and its depth.
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> near_target_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> near_view_;
  Microsoft::WRL::ComPtr<ID3D11DepthStencilView> near_depth_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> near_pixel_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> output_;
  Microsoft::WRL::ComPtr<IDXGISurface> output_surface_;  // (compared only: the target drawn into)
  Microsoft::WRL::ComPtr<IDWriteFactory> text_factory_;
  Microsoft::WRL::ComPtr<IDWriteTextFormat> spine_format_;
  Microsoft::WRL::ComPtr<IDWriteTextFormat> row_format_;
  std::array<Kept, kKept> kept_;
  std::array<Drawn, kMostDrawn> drawn_{};  // (this picture's cases: kept, not made each picture)
  video::layout::Box lie_{};               // (where they lie, in the canvas's units: reach())
  // The shadows' buffer (one channel: how much shade) and its look.
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> shades_target_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shades_view_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> shades_pixel_;  // the buffer laid over the band
  Microsoft::WRL::ComPtr<ID3D11BlendState> gather_;         // shade over shade, in the one channel
  Microsoft::WRL::ComPtr<ID3D11SamplerState> even_;         // linear, clamped
  std::uint32_t shades_width_ = 0;
  std::uint32_t shades_height_ = 0;
  std::uint32_t shades_scale_ = 0;  // the scale the buffer was made for
  std::uint32_t shadow_scale_ = 1;
  float ground_share_ = 1.0F;  // the shadows' strength (set_ground_share)
  // The visualizer's light: where its picture is, and its colors across the band (one row) when
  // glowing_ (drawn this time; glow_above_: it lies above the band).
  VisualLight visual_light_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> glow_target_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> glow_view_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> glow_pixel_;
  bool glowing_ = false;
  bool glow_above_ = true;
  // The still band lit by the visualizer: drawn whole, the parts of it its cases cover (box_parts.h)
  // are kept without the light (as the target holds them), with the factor the light takes at each
  // pixel (the cases' surfaces', over case_shaders.hlsl's kFactorRange), so that each picture after is
  // one pass over those parts alone - the kept pixels and the light times the factor (relight;
  // case_shaders.hlsl lit_ps).
  // Made when the band is drawn whole still and lit; let go when it is drawn whole otherwise.
  [[nodiscard]] bool still_lit() const noexcept { return lights() && !moving(); }
  // The band's whole pixels (the shadows stay in them), and those of them on the picture.
  [[nodiscard]] video::layout::Box whole_of(const video::layout::BandGeometry& geometry) const noexcept;
  [[nodiscard]] video::layout::Box whole_of_box(const video::layout::Box& canvas) const noexcept;
  [[nodiscard]] video::layout::Box on_picture(const video::layout::Box& whole) const noexcept;
  [[nodiscard]] bool ready_kept(const video::layout::Box& box);
  void draw_cases(std::span<const Drawn> cases, const video::layout::BandGeometry& geometry);
  [[nodiscard]] video::layout::Box reach_of(std::span<const Drawn> cases) const noexcept;
  [[nodiscard]] bool keep_band(std::span<const Drawn> cases, const video::layout::BandGeometry& geometry);
  void draw_lit(const video::layout::Box& box);
  void let_go_kept() noexcept;
  void tell_unkept(const char* what, const video::layout::Box& seen, const video::layout::Box& other);
  Microsoft::WRL::ComPtr<ID3D11Texture2D> kept_band_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> kept_view_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> factor_target_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> factor_view_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> lit_pixel_;
  video::layout::Box kept_box_;  // what is kept: round its parts (the picture's pixels)
  std::array<video::layout::Box, Relit::kMost> kept_parts_{};  // the cases' parts (the picture's pixels)
  std::size_t kept_part_count_ = 0;
  video::layout::Box kept_whole_;  // the band's whole pixels on the picture, when it was kept
  bool kept_above_ = false;        // the visualizer lay above the band
  bool kept_ready_ = false;
  bool told_unkept_ = false;
  video::layout::Surround surround_;  // the backdrop's light (white: none)
  BandClock* clock_ = nullptr;
  float scale_ = 1.0F;  // the canvas's units to pixels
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
  UINT near_width_ = 1;  // the half-size buffer's, as made
  UINT near_height_ = 1;
  std::uint32_t samples_ = 1;
  bool broken_ = false;  // the pipeline could not be made: the flat style draws instead
};

}  // namespace foc::layout
