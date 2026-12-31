// Shared pictures (shared_pictures.h) turned into NV12 (or P010, 10 bits) on another
// device - the encoder's - without leaving the graphics card. The card's 3D engine draws the
// conversion (nv12_shaders.hlsl), with exactly the in-memory arithmetic (nv12.h: BT.709,
// limited range): a few microseconds of the processor's time, a fifth of the card's
// time the video processor takes (measured: tests/test_convert_shader.cpp). Where the
// device cannot draw into NV12's planes, or the picture is in another format, the
// card's video processor converts instead (the same arithmetic but its own colour
// filtering, and it holds the calling thread until it is done: ~0.7 ms at 1080p).
#pragma once

#include "core/attributes.h"
#include "core/video/codec.h"
#include "shared_pictures.h"

#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace foc::video {

class GpuNv12 {
 public:
  // On `device` (made with video support); pictures of `width` x `height`, made NV12 or
  // (`depth` Ten) P010.
  GpuNv12(ID3D11Device& device, std::uint32_t width, std::uint32_t height, Depth depth = Depth::Eight);
  ~GpuNv12() = default;
  GpuNv12(const GpuNv12&) = delete;
  GpuNv12& operator=(const GpuNv12&) = delete;
  GpuNv12(GpuNv12&&) = delete;
  GpuNv12& operator=(GpuNv12&&) = delete;

  // The picture as NV12 (P010), in one of a small ring of textures (each kept until it comes
  // round again: long after the encoder is done with it); null if it could not be had
  // (another size, the writer replacing it just then, no video processor).
  [[nodiscard]] ID3D11Texture2D* convert(const SharedPicture& picture);
  // The same for a picture of this device's own (B8G8R8A8, the size wanted), not shared.
  [[nodiscard]] ID3D11Texture2D* convert(ID3D11Texture2D& picture);
  // A layout (the size wanted) with the visualizer's picture set into it, as NV12 in one
  // go: `visual` is read where it is - the place at `origin`, `place` in size - not drawn
  // into the layout first; a visual smaller than its place is scaled up into it
  // (Catmull-Rom). Only where the 3D engine converts (shades()); null otherwise.
  [[nodiscard]] ID3D11Texture2D* convert(ID3D11Texture2D& layout, ID3D11Texture2D& visual, POINT origin,
                                         SIZE place);
  // A layer (the size wanted, premultiplied: a layout that leaves the visualizer to be seen) laid over
  // the visualizer's picture, which is the whole picture - scaled up to it if smaller - as NV12 in
  // one go. Only where the 3D engine converts (shades()); null otherwise.
  [[nodiscard]] ID3D11Texture2D* convert_under(ID3D11Texture2D& layer, ID3D11Texture2D& visual);
  // Whether pictures of `input`'s format are converted by the 3D engine (what the calls
  // above need). Sets the converter up for them.
  [[nodiscard]] bool shades(DXGI_FORMAT input);

  // A shrunk copy - B8G8R8A8, `width` x `height` - of `area` of the picture converted last
  // (the layout with the visualizer in its place, as converted), drawn on the card right
  // after it; null where the 3D engine does not convert, or if it could not be made. The
  // texture is this object's, drawn into again by the next call. `visual_alone`: of a layer laid over
  // the visualizer's picture (convert_under), that picture without the layer.
  [[nodiscard]] ID3D11Texture2D* shrink(const RECT& area, UINT width, UINT height, bool visual_alone = false);

  // The device it converts on.
  [[nodiscard]] ID3D11Device& device() const noexcept { return *device_.Get(); }

  // Which way it converts: the 3D engine (true) or the video processor.
  [[nodiscard]] bool shaded() const noexcept { return shaded_; }

  // Why the last conversion failed.
  [[nodiscard]] const std::string& problem() const noexcept FOC_LIFETIMEBOUND { return problem_; }

 private:
  // (The encoder's thread holds one picture and one more waits for it: encoder_feed.h.)
  static constexpr std::size_t kOutputs = 6;

  struct Input {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> lock;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> view;  // for the video processor
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> resource;   // for the shaders
  };
  struct Output {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> view;  // for the video processor
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> brightness;    // the shaders' targets: its planes
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> colour;
  };

  [[nodiscard]] bool fail(std::string why);
  [[nodiscard]] bool ready(DXGI_FORMAT input);
  [[nodiscard]] bool ready_shaders(DXGI_FORMAT input);
  [[nodiscard]] bool ready_processor(DXGI_FORMAT input);
  [[nodiscard]] bool open(const SharedPicture& picture);
  // `picture` as `kept` has it for this device's way of converting (made once per texture).
  [[nodiscard]] bool keep(ID3D11Texture2D& picture, Input& kept);
  // Where the visualizer's picture goes (nv12_shaders.hlsl's Place), in pixels, and its
  // own size; an extent of 0: none, a plain conversion. (Two rows of four: a constant
  // buffer is whole 16-byte rows.)
  struct Place {
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int32_t source_width = 0;
    std::int32_t source_height = 0;
    std::int32_t under = 0;  // not 0: the layout is a layer over the visualizer's picture
    std::int32_t unused = 0;
    bool operator==(const Place&) const = default;
  };
  void place(const Place& wanted);
  // shrink()'s area: its corner, and the picture's pixels a shrunk pixel stands for.
  struct Shrink {
    float from_x = 0.0F;
    float from_y = 0.0F;
    float scale_x = 1.0F;
    float scale_y = 1.0F;
  };
  [[nodiscard]] bool ready_shrink(UINT width, UINT height);
  // `input` into the next output, the way this device converts; null if it failed.
  // The layout and the visualizer's picture kept for drawing, and drawn with `wanted`.
  [[nodiscard]] ID3D11Texture2D* draw_placed(ID3D11Texture2D& layout, ID3D11Texture2D& visual,
                                             const Place& wanted);
  [[nodiscard]] ID3D11Texture2D* blt(const Input& input);
  [[nodiscard]] ID3D11Texture2D* draw(const Input& input, const Input* visual);
  [[nodiscard]] ID3D11Texture2D* process(const Input& input);
  void colours();

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11VideoDevice> video_;
  Microsoft::WRL::ComPtr<ID3D11VideoContext> video_context_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessor> processor_;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> cover_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> brightness_;  // (10 bits: their 10-bit forms)
  Microsoft::WRL::ComPtr<ID3D11PixelShader> colour_;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> place_buffer_;  // the shaders' Place
  Microsoft::WRL::ComPtr<ID3D11SamplerState> smooth_;  // the shaders' sampler: bilinear, clamped
  Place placed_;                                       // what place_buffer_ holds
  std::shared_ptr<const SharedRing> ring_;             // the ring the inputs were opened from
  std::array<Input, kSharedSlots> inputs_;
  Input local_;  // the last local picture converted
  // The visualizer's pictures set into a layout: its ring's textures, as they come round.
  std::array<Input, kSharedSlots> visuals_;
  std::size_t next_visual_ = 0;
  std::array<Output, kOutputs> outputs_;
  // shrink()'s: its shader and area, its texture and the size that was made for; and what the
  // last conversion drew from (the layout's input, the visualizer's or none).
  Microsoft::WRL::ComPtr<ID3D11PixelShader> shrunk_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> shrink_buffer_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> small_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> small_view_;
  const Input* drawn_ = nullptr;
  const Input* drawn_visual_ = nullptr;
  UINT small_width_ = 0;
  UINT small_height_ = 0;
  std::string problem_;
  std::size_t next_output_ = 0;
  std::uint32_t width_;
  std::uint32_t height_;
  Depth depth_;
  DXGI_FORMAT input_format_ = DXGI_FORMAT_UNKNOWN;  // the pictures' (what the outputs were made for)
  bool shaded_ = false;                             // the 3D engine converts (else the video processor)
};

}  // namespace foc::video
