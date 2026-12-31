// The cast picture, composed on the encoder's graphics card: the layout (cover, text,
// times, progress; the classic one in layout_painter.h, layout C in layout/layout_c.h) drawn with Direct2D on
// the encoder's own device, and the visualizer's latest picture in its place - straight from the card when it
// stayed there (zero copy), else uploaded once. The result is a BGRA texture of the
// output's size, for the video processor to turn into the encoder's NV12.
// Or the visualizer is the whole picture (Render > Layout, Visualizer: Whole picture) and the layout a
// layer over it, see-through where it draws nothing: drawn only when it changes, as ever, and laid
// over each of the visualizer's pictures by the conversion (GpuNv12::convert_under) - or here, into a
// second texture, where the conversion cannot or the picture came from memory.
#pragma once

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "component/video/compose/layout_painter.h"
#include "component/video/layout/band_worker.h"
#include "component/video/layout/layout_c.h"
#include "component/video/layout/layout_choice.h"
#include "component/video/vis_host.h"
#include "core/attributes.h"
#include "core/video/gpu/shared_pictures.h"

namespace foc {

class CastComposer {
 public:
  // On `device` (the encoder's: video and BGRA support); pictures of `width` x `height`, laid
  // out as `choice` says (Render > Layout).
  CastComposer(ID3D11Device& device, std::uint32_t width, std::uint32_t height,
               const layout::LayoutChoice& choice);
  ~CastComposer();
  CastComposer(const CastComposer&) = delete;
  CastComposer& operator=(const CastComposer&) = delete;
  CastComposer(CastComposer&&) = delete;
  CastComposer& operator=(CastComposer&&) = delete;

  // Everything could be made; problem() says why not.
  [[nodiscard]] bool ready() const noexcept { return target_ != nullptr; }
  [[nodiscard]] const std::string& problem() const noexcept FOC_LIFETIMEBOUND { return problem_; }

  // The visualizer's place at an output of this size, in pixels (it is hosted at that size,
  // or smaller and scaled up into it: draw_scale.h): its own place in the layout, or all of the picture.
  [[nodiscard]] static SIZE visualiser_size(std::uint32_t width, std::uint32_t height,
                                            const layout::LayoutChoice& choice);
  // The seek bar's place at an output of this size, in pixels (a waveform is hosted at that size).
  [[nodiscard]] static SIZE bar_size(std::uint32_t width, std::uint32_t height,
                                     const video::layout::BandShape& shape);

  void set_cover(const layout::CoverPixels& cover);
  // The layout changed from `before` to `choice` here and now: taken by this composer if it can be
  // (layout_scope.h: the same style, the timeline neither on nor off) - its covers, its track's text
  // and its band kept. False: it cannot be (a new composer, then).
  [[nodiscard]] bool retune(const layout::LayoutChoice& before, const layout::LayoutChoice& choice);
  // Layout C's (nothing in the classic layout): the track's text, and the releases around it.
  void set_litany(const video::layout::Litany& litany);
  void set_band(const layout::BandPlan& plan);
  // Covers out of layout C's band for a while are let go (once a second).
  void let_go_unused(std::chrono::steady_clock::time_point now) noexcept;
  // Layout C's covers move (the 3D style's Liveliness): every picture is a new one, its band
  // drawn again.
  [[nodiscard]] bool moving() const noexcept { return layout_c_ != nullptr && layout_c_->moving(); }

  // Drawn in the visualizer's place over its picture, by the Chromecast preview (its stand-in
  // spectrum, a note): the cast has none. Only inside the place given, in canvas units.
  class Overlay {
   public:
    virtual ~Overlay() = default;
    // It looks different since it was last drawn: the place is drawn again.
    [[nodiscard]] virtual bool changed() noexcept = 0;
    // `picture`: the visualizer's picture was drawn there first.
    virtual void paint(ID2D1DeviceContext& context, D2D1_RECT_F area, bool picture) = 0;

   protected:
    Overlay() = default;
    Overlay(const Overlay&) = default;
    Overlay& operator=(const Overlay&) = default;
    Overlay(Overlay&&) = default;
    Overlay& operator=(Overlay&&) = default;
  };
  // Null: none. It must outlive this, or be set to null first.
  void set_overlay(Overlay* overlay) noexcept { overlay_ = overlay; }
  // The last compose() drew something (else the picture is as it was).
  [[nodiscard]] bool drew() const noexcept { return drew_; }

  // How long the last compose() took, by step (microseconds).
  struct Timing {
    std::uint32_t acquire_us = 0;   // waiting for the visualizer's shared picture
    std::uint32_t paint_us = 0;     // the drawing calls
    std::uint32_t end_draw_us = 0;  // Direct2D carrying them out
  };
  // Layout C's band as the card took it (one band in a few is timed: none, mostly), how coarse its
  // shadows are drawn, the pictures whose text was laid from the one kept (since asked), and what has
  // it drawn anew in every picture (empty: nothing - only when it changes).
  struct BandCard {
    std::optional<layout::BandClock::Sample> sample;
    layout::LayoutC::ShadowState shadows;
    std::uint32_t text_reused = 0;
    std::string_view every_picture;
  };
  [[nodiscard]] BandCard take_band_card();
  // A frame's time (microseconds): what the band's card time is judged against.
  void set_frame_interval(std::uint32_t micros);
  [[nodiscard]] Timing timing() const noexcept { return timing_; }

  // The picture with `now` and the visualizer's `picture` (none yet: number 0); null if
  // it could not be drawn (problem() says why).
  // `wave`: the seek bar's waveform (Bar style: Waveform), drawn in the bar's place; none: the bar.
  [[nodiscard]] ID3D11Texture2D* compose(const layout::NowPlaying& now, const HostedFrame& picture,
                                         const HostedFrame* wave = nullptr);

  // The visualizer's picture is left for the conversion to set into the layout
  // (GpuNv12::convert with a visual) when it came on the graphics card: Direct2D never
  // draws the visualizer's place, and a frame where only the visualizer changed draws
  // nothing at all. Off until the converter says it can.
  void fold_visualiser(bool fold) noexcept { fold_ = fold; }
  // After compose(): the visualizer's picture to set in, when left out of the layout; null
  // when the layout holds it (a picture from memory, or none).
  [[nodiscard]] ID3D11Texture2D* folded_visual() const noexcept {
    return folded_ && held_ != nullptr ? held_->texture.Get() : nullptr;
  }
  // Where it goes, in pixels: the top left of the visualizer's place, and its size.
  [[nodiscard]] POINT visualiser_origin() const noexcept;
  [[nodiscard]] SIZE visualiser_place() const noexcept { return place_; }
  // After compose(), with a folded_visual(): it is the whole picture and what compose() gave the layer
  // to lay over it (premultiplied), not a layout to set it into.
  [[nodiscard]] bool visual_under() const noexcept { return under_; }

 private:
  struct Opened {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> lock;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap;            // Direct2D's view of it
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;  // shaders' (none: the band not lit by it)
  };

  [[nodiscard]] bool fail(std::string why);
  // Where the visualizer's picture is now, for the light the band takes from it.
  [[nodiscard]] layout::VisualLight visual_light(const ID2D1Bitmap1* visual, bool fold) const noexcept;
  // The visualizer's light handed to the layout; whether its band is drawn for this picture: its covers
  // move, or the visualizer lights them and has a new picture.
  [[nodiscard]] bool band_for(const ID2D1Bitmap1* visual, bool fold, bool new_visual);
  // The visualizer's picture into its place (`area`), unless the conversion sets it in; the overlay.
  void draw_visual(ID2D1Bitmap1* visual, bool fold, D2D1_RECT_F area);
  // The layer laid over the visualizer's picture (none: the background) in a texture of its own, when
  // either `changed`; null if it could not be.
  [[nodiscard]] ID3D11Texture2D* flattened(ID2D1Bitmap1* visual, bool changed);
  [[nodiscard]] bool ready_flat();
  // A new picture of the visualizer's, kept on this device for as long as it is the
  // latest: held where it is on the card (shared; false if its texture was not free
  // just then) or uploaded from memory.
  void take_new(const HostedFrame& picture);
  [[nodiscard]] bool take_shared(const video::SharedPicture& picture);
  [[nodiscard]] bool open(Opened& opened, std::size_t slot);
  void let_go() noexcept;
  [[nodiscard]] ID2D1Bitmap1* uploaded_bitmap(const HostedFrame& picture);
  // The waveform's newest picture uploaded (none: let go), and handed to layout C.
  void take_wave(const HostedFrame* wave);
  // The layout chosen: its bar's filled pixels; drawn whole or one part of it (inside BeginDraw).
  [[nodiscard]] int bar_pixels(const layout::NowPlaying& now) const noexcept;
  void paint_whole(const layout::NowPlaying& now, const std::function<void(D2D1_RECT_F)>& visualiser);
  void paint_part(layout::Painter::Part part, const layout::NowPlaying& now,
                  const std::function<void(D2D1_RECT_F)>& visualiser);
  // The parts that changed since the picture was drawn.
  struct Changed {
    bool visualiser = false;
    bool times = false;
    bool bar = false;
    bool band = false;
  };
  void paint_parts(const Changed& changed, const layout::NowPlaying& now,
                   const std::function<void(D2D1_RECT_F)>& visualiser);

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID2D1Factory1> factory_;
  Microsoft::WRL::ComPtr<ID2D1DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> output_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>
      output_view_;  // (the visualizer drawn on it lights the band)
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> target_;
  // The layer over the visualizer, as one picture (flattened()): made when first needed.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> flat_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> flat_view_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> flat_target_;
  layout::Painter painter_;
  std::unique_ptr<layout::LayoutC> layout_c_;  // layout C; none: the classic layout (painter_)
  D2D1_RECT_F area_{};                         // the visualizer's place, in canvas units
  // The visualizer's pictures: those shared on the card (per ring and slot), and the one
  // uploaded from memory.
  std::shared_ptr<const video::SharedRing> ring_;
  std::array<Opened, video::kSharedSlots> opened_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> uploaded_;
  std::uint64_t uploaded_number_ = 0;
  // The seek bar's waveform: its picture, which it is, and its background's color (its top row's).
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> wave_;
  std::uint64_t wave_number_ = 0;
  std::uint32_t wave_key_ = 0;
  std::vector<std::uint32_t> wave_opaque_;  // the strip's pixels, made opaque (as large as the strip)
  // The latest shared picture: read where it is, its texture held (the visualizer's
  // ring has others to write the next pictures into) until a newer one is taken, so that
  // the layout can be drawn again with it. Nothing is copied.
  Opened* held_ = nullptr;          // in opened_
  ID2D1Bitmap1* visual_ = nullptr;  // what goes in the visualizer's place (held_'s or uploaded_)
  Overlay* overlay_ = nullptr;      // see set_overlay
  bool fold_ = false;               // see fold_visualiser
  bool folded_ = false;             // the last compose() left the visualizer out
  bool under_ = false;              // the visualizer is the whole picture, the layout a layer over it
  bool flat_drawn_ = false;         // flat_ holds a picture
  bool drew_ = false;               // see drew()
  std::uint64_t taken_number_ = 0;  // the picture it shows
  std::string problem_;
  float scale_ = 1.0F;  // canvas units to pixels
  SIZE place_{};        // the visualizer's place, in pixels
  Timing timing_;
  // What the picture shows now: the next compose() draws only what differs (the
  // picture is kept from one to the next). `whole_`: everything is to be drawn.
  bool whole_ = true;
  std::array<std::wstring, layout::kScripts.size()> drawn_lines_;
  std::wstring drawn_elapsed_;
  std::wstring drawn_total_;
  std::uint32_t drawn_accent_ = 0;
  int drawn_bar_ = -1;
  std::uint64_t drawn_wave_ = 0;
  ID2D1Bitmap1* drawn_visual_ = nullptr;  // (compared only, never used)
  std::uint64_t drawn_number_ = 0;
  bool drawn_playing_ = false;
};

}  // namespace foc
