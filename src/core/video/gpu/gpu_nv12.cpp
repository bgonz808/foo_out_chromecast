#include "gpu_nv12.h"

#include <Windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <d3d11_3.h>

#include <array>
#include <cstddef>
#include <format>
#include <span>
#include <string>
#include <utility>

#include "core/timing/life_stages.h"

// Bytecode fxc made from nv12_shaders.hlsl when the component was built.
#include "nv12_brightness.h"
#include "nv12_brightness10.h"
#include "nv12_colour.h"
#include "nv12_colour10.h"
#include "nv12_cover.h"
#include "nv12_shrunk.h"

namespace foc::video {

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kFree = 0;  // shared_pictures.h's keys
constexpr UINT kFilled = 1;
// The writer holds a texture only while it queues one copy: never long.
constexpr DWORD kWriterWaitMs = 4;
constexpr UINT kRate = 60;  // a hint for the processor; it converts single pictures

// The outputs' format, and their planes' as render targets.
struct Planes {
  DXGI_FORMAT whole;
  DXGI_FORMAT brightness;
  DXGI_FORMAT colour;
  const char* name;
};
constexpr Planes planes_of(Depth depth) noexcept {
  if (depth == Depth::Ten) {
    return {.whole = DXGI_FORMAT_P010,
            .brightness = DXGI_FORMAT_R16_UNORM,
            .colour = DXGI_FORMAT_R16G16_UNORM,
            .name = "P010"};
  }
  return {.whole = DXGI_FORMAT_NV12,
          .brightness = DXGI_FORMAT_R8_UNORM,
          .colour = DXGI_FORMAT_R8G8_UNORM,
          .name = "NV12"};
}

}  // namespace

GpuNv12::GpuNv12(ID3D11Device& device, std::uint32_t width, std::uint32_t height, Depth depth)
    : device_(&device), width_(width), height_(height), depth_(depth) {
  device.GetImmediateContext(context_.GetAddressOf());
  if (device_.As(&video_) < 0 || context_.As(&video_context_) < 0) {
    video_.Reset();
    video_context_.Reset();
    problem_ = "The graphics device has no video processor.";
  }
}

bool GpuNv12::fail(std::string why) {
  problem_ = std::move(why);
  return false;
}

// A processor from `input` pictures to NV12 (P010), and its output textures.
bool GpuNv12::ready(DXGI_FORMAT input) {
  if ((shaded_ || processor_ != nullptr) && input == input_format_) {
    return true;
  }
  processor_.Reset();
  enumerator_.Reset();
  outputs_ = {};
  inputs_ = {};
  ring_.reset();
  local_ = {};
  visuals_ = {};
  shaded_ = false;
  input_format_ = DXGI_FORMAT_UNKNOWN;
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width_;
  description.Height = height_;
  description.MipLevels = 1;
  description.ArraySize = 1;
  const Planes planes = planes_of(depth_);
  description.Format = planes.whole;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_RENDER_TARGET;
  for (Output& output : outputs_) {
    if (device_->CreateTexture2D(&description, nullptr, output.texture.GetAddressOf()) < 0) {
      outputs_ = {};
      return fail(std::format("The {} pictures could not be made.", planes.name));
    }
  }
  if (ready_shaders(input)) {
    shaded_ = true;
    input_format_ = input;
    return true;
  }
  return ready_processor(input);
}

// The 3D engine's way: the shaders, and the outputs' planes as their targets. Only for
// 8-bit pictures read as they are stored (an sRGB format would be read linearized).
bool GpuNv12::ready_shaders(DXGI_FORMAT input) {
  if (input != DXGI_FORMAT_B8G8R8A8_UNORM && input != DXGI_FORMAT_R8G8B8A8_UNORM) {
    return false;
  }
  ComPtr<ID3D11Device3> device;
  if (device_.As(&device) < 0) {
    return false;  // no plane views before Direct3D 11.3
  }
  if (cover_ == nullptr) {
    const bool ten = depth_ == Depth::Ten;
    const std::span<const BYTE> cover(kCoverShader);
    const std::span<const BYTE> brightness =
        ten ? std::span<const BYTE>(kBrightness10Shader) : std::span<const BYTE>(kBrightnessShader);
    const std::span<const BYTE> colour =
        ten ? std::span<const BYTE>(kColour10Shader) : std::span<const BYTE>(kColourShader);
    const D3D11_RASTERIZER_DESC raster{.FillMode = D3D11_FILL_SOLID,
                                       .CullMode = D3D11_CULL_NONE,
                                       .FrontCounterClockwise = FALSE,
                                       .DepthBias = 0,
                                       .DepthBiasClamp = 0.0F,
                                       .SlopeScaledDepthBias = 0.0F,
                                       .DepthClipEnable = TRUE,
                                       .ScissorEnable = FALSE,
                                       .MultisampleEnable = FALSE,
                                       .AntialiasedLineEnable = FALSE};
    if (device->CreateVertexShader(cover.data(), cover.size(), nullptr, cover_.GetAddressOf()) < 0 ||
        device->CreatePixelShader(brightness.data(), brightness.size(), nullptr, brightness_.GetAddressOf()) <
            0 ||
        device->CreatePixelShader(colour.data(), colour.size(), nullptr, colour_.GetAddressOf()) < 0 ||
        device->CreateRasterizerState(&raster, rasterizer_.GetAddressOf()) < 0) {
      cover_.Reset();
      return false;
    }
    const Place none;
    const D3D11_BUFFER_DESC place{.ByteWidth = sizeof(Place),
                                  .Usage = D3D11_USAGE_DEFAULT,
                                  .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
                                  .CPUAccessFlags = 0,
                                  .MiscFlags = 0,
                                  .StructureByteStride = 0};
    const D3D11_SUBRESOURCE_DATA initial{.pSysMem = &none, .SysMemPitch = 0, .SysMemSlicePitch = 0};
    const D3D11_SAMPLER_DESC smooth{.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
                                    .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
                                    .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
                                    .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
                                    .MipLODBias = 0.0F,
                                    .MaxAnisotropy = 1,
                                    .ComparisonFunc = D3D11_COMPARISON_NEVER,
                                    .BorderColor = {0.0F, 0.0F, 0.0F, 0.0F},
                                    .MinLOD = 0.0F,
                                    .MaxLOD = D3D11_FLOAT32_MAX};
    if (device->CreateBuffer(&place, &initial, place_buffer_.GetAddressOf()) < 0 ||
        device->CreateSamplerState(&smooth, smooth_.GetAddressOf()) < 0) {
      cover_.Reset();
      return false;
    }
    placed_ = none;
  }
  const Planes planes = planes_of(depth_);
  for (Output& output : outputs_) {
    D3D11_RENDER_TARGET_VIEW_DESC1 plane{};
    plane.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    plane.Format = planes.brightness;
    ComPtr<ID3D11RenderTargetView1> brightness;
    ComPtr<ID3D11RenderTargetView1> colour;
    if (device->CreateRenderTargetView1(output.texture.Get(), &plane, &brightness) < 0) {
      return false;
    }
    plane.Format = planes.colour;
    plane.Texture2D.PlaneSlice = 1;  // NOLINT(cppcoreguidelines-pro-type-union-access): Direct3D's own union
    if (device->CreateRenderTargetView1(output.texture.Get(), &plane, &colour) < 0 ||
        brightness.As(&output.brightness) < 0 || colour.As(&output.colour) < 0) {
      return false;
    }
  }
  return true;
}

// The video processor's way.
bool GpuNv12::ready_processor(DXGI_FORMAT input) {
  if (video_ == nullptr) {
    return fail("The graphics device has no video processor.");
  }
  D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
  content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
  content.InputFrameRate = DXGI_RATIONAL{.Numerator = kRate, .Denominator = 1};
  content.InputWidth = width_;
  content.InputHeight = height_;
  content.OutputFrameRate = DXGI_RATIONAL{.Numerator = kRate, .Denominator = 1};
  content.OutputWidth = width_;
  content.OutputHeight = height_;
  content.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
  if (video_->CreateVideoProcessorEnumerator(&content, enumerator_.GetAddressOf()) < 0) {
    return fail("The video processor does not take this size.");
  }
  const Planes planes = planes_of(depth_);
  UINT support = 0;
  if (enumerator_->CheckVideoProcessorFormat(input, &support) < 0 ||
      (support & static_cast<UINT>(D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT)) == 0 ||
      enumerator_->CheckVideoProcessorFormat(planes.whole, &support) < 0 ||
      (support & static_cast<UINT>(D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)) == 0) {
    return fail(std::format("The video processor does not convert this picture format to {}.", planes.name));
  }
  if (video_->CreateVideoProcessor(enumerator_.Get(), 0, processor_.GetAddressOf()) < 0) {
    return fail("The video processor could not be made.");
  }
  D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC as_output{};
  as_output.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
  for (Output& output : outputs_) {
    if (video_->CreateVideoProcessorOutputView(output.texture.Get(), enumerator_.Get(), &as_output,
                                               output.view.GetAddressOf()) < 0) {
      processor_.Reset();
      return fail(std::format("The {} pictures could not be made.", planes.name));
    }
  }
  input_format_ = input;
  colours();
  return true;
}

// As nv12.h: the picture is full-range RGB, BT.709; the result limited-range YCbCr,
// BT.709. Nothing else done to it (no automatic enhancement).
void GpuNv12::colours() {
  video_context_->VideoProcessorSetStreamFrameFormat(processor_.Get(), 0,
                                                     D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
  video_context_->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0, FALSE);
  if (ComPtr<ID3D11VideoContext1> newer; video_context_.As(&newer) >= 0) {
    newer->VideoProcessorSetStreamColorSpace1(processor_.Get(), 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    newer->VideoProcessorSetOutputColorSpace1(processor_.Get(), DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    return;
  }
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE stream{};
  stream.RGB_Range = 0;     // 0-255
  stream.YCbCr_Matrix = 1;  // BT.709
  stream.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
  video_context_->VideoProcessorSetStreamColorSpace(processor_.Get(), 0, &stream);
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE output{};
  output.YCbCr_Matrix = 1;  // BT.709
  output.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
  video_context_->VideoProcessorSetOutputColorSpace(processor_.Get(), &output);
}

// The picture's texture, opened on this device (once per ring and slot).
bool GpuNv12::open(const SharedPicture& picture) {
  if (picture.ring != ring_) {
    inputs_ = {};
    ring_ = picture.ring;
  }
  const std::size_t slot = picture.slot;
  Input& input = inputs_.at(slot);
  if (input.view != nullptr || input.resource != nullptr) {
    return true;
  }
  const life_stages::Timed timed(life_stages::Part::RingOpened, life_stages::Way::SetUp);
  input.texture = texture_on(*device_.Get(), *ring_, slot);
  if (input.texture == nullptr || input.texture.As(&input.lock) < 0) {
    input = {};
    return fail("The shared picture could not be opened on the encoder's graphics card.");
  }
  if (shaded_) {
    if (device_->CreateShaderResourceView(input.texture.Get(), nullptr, input.resource.GetAddressOf()) < 0) {
      input = {};
      return fail("The shared picture cannot be read on the encoder's graphics card.");
    }
    return true;
  }
  D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC as_input{};
  as_input.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
  if (video_->CreateVideoProcessorInputView(input.texture.Get(), enumerator_.Get(), &as_input,
                                            input.view.GetAddressOf()) < 0) {
    input = {};
    return fail("The video processor does not take the shared picture.");
  }
  return true;
}

ID3D11Texture2D* GpuNv12::convert(const SharedPicture& picture) {
  if (picture.ring == nullptr || picture.slot >= kSharedSlots || picture.ring->width != width_ ||
      picture.ring->height != height_) {
    (void)fail("The shared picture is not the size wanted.");
    return nullptr;
  }
  if (!ready(picture.ring->format) || !open(picture)) {
    return nullptr;
  }
  const Input& input = inputs_.at(picture.slot);
  if (input.lock->AcquireSync(kFilled, kWriterWaitMs) != S_OK) {
    (void)fail("The shared picture was being replaced.");
    return nullptr;
  }
  ID3D11Texture2D* converted = blt(input);
  input.lock->ReleaseSync(kFree);
  return converted;
}

ID3D11Texture2D* GpuNv12::convert(ID3D11Texture2D& picture) {
  D3D11_TEXTURE2D_DESC description{};
  picture.GetDesc(&description);
  if (description.Width != width_ || description.Height != height_) {
    (void)fail("The picture is not the size wanted.");
    return nullptr;
  }
  if (!ready(description.Format) || !keep(picture, local_)) {
    return nullptr;
  }
  return blt(local_);
}

ID3D11Texture2D* GpuNv12::convert(ID3D11Texture2D& layout, ID3D11Texture2D& visual, POINT origin,
                                  SIZE place) {
  D3D11_TEXTURE2D_DESC description{};
  layout.GetDesc(&description);
  D3D11_TEXTURE2D_DESC visual_description{};
  visual.GetDesc(&visual_description);
  if (description.Width != width_ || description.Height != height_) {
    (void)fail("The picture is not the size wanted.");
    return nullptr;
  }
  // (Red first or blue first: the shader reads colours, not bytes.)
  const bool readable = visual_description.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                        visual_description.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
  if (!shades(description.Format) || !readable) {
    (void)fail("The visualizer's picture cannot be set into the layout here.");
    return nullptr;
  }
  // (A visual larger than its place is read as it is, its corner in the place: the
  // shader scales up only.)
  const auto source_width = static_cast<std::int32_t>(visual_description.Width);
  const auto source_height = static_cast<std::int32_t>(visual_description.Height);
  const bool smaller = source_width <= place.cx && source_height <= place.cy;
  return draw_placed(layout, visual,
                     Place{.left = origin.x,
                           .top = origin.y,
                           .width = smaller ? static_cast<std::int32_t>(place.cx) : source_width,
                           .height = smaller ? static_cast<std::int32_t>(place.cy) : source_height,
                           .source_width = source_width,
                           .source_height = source_height,
                           .under = 0,
                           .unused = 0});
}

ID3D11Texture2D* GpuNv12::convert_under(ID3D11Texture2D& layer, ID3D11Texture2D& visual) {
  D3D11_TEXTURE2D_DESC description{};
  layer.GetDesc(&description);
  D3D11_TEXTURE2D_DESC visual_description{};
  visual.GetDesc(&visual_description);
  if (description.Width != width_ || description.Height != height_) {
    (void)fail("The picture is not the size wanted.");
    return nullptr;
  }
  const bool readable = visual_description.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                        visual_description.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
  if (!shades(description.Format) || !readable) {
    (void)fail("The layout cannot be laid over the visualizer's picture here.");
    return nullptr;
  }
  return draw_placed(layer, visual,
                     Place{.left = 0,
                           .top = 0,
                           .width = static_cast<std::int32_t>(width_),
                           .height = static_cast<std::int32_t>(height_),
                           .source_width = static_cast<std::int32_t>(visual_description.Width),
                           .source_height = static_cast<std::int32_t>(visual_description.Height),
                           .under = 1,
                           .unused = 0});
}

ID3D11Texture2D* GpuNv12::draw_placed(ID3D11Texture2D& layout, ID3D11Texture2D& visual, const Place& wanted) {
  // The view kept for this texture, or the oldest one's place taken for it.
  Input* kept = nullptr;
  for (Input& known : visuals_) {
    if (known.texture.Get() == &visual && known.resource != nullptr) {
      kept = &known;
    }
  }
  if (kept == nullptr) {
    kept = &visuals_.at(next_visual_);
    next_visual_ = (next_visual_ + 1) % visuals_.size();
  }
  if (!keep(layout, local_) || !keep(visual, *kept)) {
    return nullptr;
  }
  place(wanted);
  return draw(local_, kept);
}

bool GpuNv12::shades(DXGI_FORMAT input) {
  return ready(input) && shaded_;
}

bool GpuNv12::keep(ID3D11Texture2D& picture, Input& kept) {
  if (kept.texture.Get() == &picture && (kept.view != nullptr || kept.resource != nullptr)) {
    return true;
  }
  kept = {};
  kept.texture = &picture;
  D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC as_input{};
  as_input.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
  const bool made =
      shaded_ ? device_->CreateShaderResourceView(&picture, nullptr, kept.resource.GetAddressOf()) >= 0
              : video_->CreateVideoProcessorInputView(&picture, enumerator_.Get(), &as_input,
                                                      kept.view.GetAddressOf()) >= 0;
  if (!made) {
    kept = {};
    return fail("The picture cannot be read for its conversion.");
  }
  return true;
}

void GpuNv12::place(const Place& wanted) {
  if (wanted == placed_) {
    return;
  }
  context_->UpdateSubresource(place_buffer_.Get(), 0, nullptr, &wanted, 0, 0);
  placed_ = wanted;
}

ID3D11Texture2D* GpuNv12::blt(const Input& input) {
  if (!shaded_) {
    return process(input);
  }
  place(Place{});  // the picture alone
  return draw(input, nullptr);
}

// The 3D engine: one triangle over each plane. Nothing waits for it here: the encoder,
// on the same device, takes the texture after it.
ID3D11Texture2D* GpuNv12::draw(const Input& input, const Input* visual) {
  drawn_ = &input;
  drawn_visual_ = visual;
  const Output& output = outputs_.at(next_output_);
  next_output_ = (next_output_ + 1) % kOutputs;
  constexpr UINT kTriangle = 3;
  constexpr float kHalf = 0.5F;
  const D3D11_VIEWPORT whole{.TopLeftX = 0.0F,
                             .TopLeftY = 0.0F,
                             .Width = static_cast<float>(width_),
                             .Height = static_cast<float>(height_),
                             .MinDepth = 0.0F,
                             .MaxDepth = 1.0F};
  const D3D11_VIEWPORT half{.TopLeftX = 0.0F,
                            .TopLeftY = 0.0F,
                            .Width = static_cast<float>(width_) * kHalf,
                            .Height = static_cast<float>(height_) * kHalf,
                            .MinDepth = 0.0F,
                            .MaxDepth = 1.0F};
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->IASetInputLayout(nullptr);
  context_->VSSetShader(cover_.Get(), nullptr, 0);
  context_->RSSetState(rasterizer_.Get());
  const std::array<ID3D11ShaderResourceView*, 2> pictures{
      input.resource.Get(), visual != nullptr ? visual->resource.Get() : nullptr};
  context_->PSSetShaderResources(0, static_cast<UINT>(pictures.size()), pictures.data());
  context_->PSSetConstantBuffers(0, 1, place_buffer_.GetAddressOf());
  context_->PSSetSamplers(0, 1, smooth_.GetAddressOf());
  context_->OMSetRenderTargets(1, output.brightness.GetAddressOf(), nullptr);
  context_->RSSetViewports(1, &whole);
  context_->PSSetShader(brightness_.Get(), nullptr, 0);
  context_->Draw(kTriangle, 0);
  context_->OMSetRenderTargets(1, output.colour.GetAddressOf(), nullptr);
  context_->RSSetViewports(1, &half);
  context_->PSSetShader(colour_.Get(), nullptr, 0);
  context_->Draw(kTriangle, 0);
  // Let go of both: the picture may be written again, the NV12 texture encoded.
  constexpr std::array<ID3D11ShaderResourceView*, 2> kNone{nullptr, nullptr};
  context_->OMSetRenderTargets(0, nullptr, nullptr);
  context_->PSSetShaderResources(0, static_cast<UINT>(kNone.size()), kNone.data());
  return output.texture.Get();
}

// shrink()'s shader, area and texture (made again for another size).
bool GpuNv12::ready_shrink(UINT width, UINT height) {
  if (shrunk_ == nullptr) {
    const std::span<const BYTE> code(kShrunkShader);
    const D3D11_BUFFER_DESC area{.ByteWidth = sizeof(Shrink),
                                 .Usage = D3D11_USAGE_DEFAULT,
                                 .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
                                 .CPUAccessFlags = 0,
                                 .MiscFlags = 0,
                                 .StructureByteStride = 0};
    if (device_->CreatePixelShader(code.data(), code.size(), nullptr, shrunk_.GetAddressOf()) < 0 ||
        device_->CreateBuffer(&area, nullptr, shrink_buffer_.GetAddressOf()) < 0) {
      shrunk_.Reset();
      return fail("The shrinking shader could not be made.");
    }
  }
  if (small_ != nullptr && width == small_width_ && height == small_height_) {
    return true;
  }
  small_.Reset();
  small_view_.Reset();
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_RENDER_TARGET;
  if (device_->CreateTexture2D(&description, nullptr, small_.GetAddressOf()) < 0 ||
      device_->CreateRenderTargetView(small_.Get(), nullptr, small_view_.GetAddressOf()) < 0) {
    small_.Reset();
    small_view_.Reset();
    return fail("The shrunk picture could not be made.");
  }
  small_width_ = width;
  small_height_ = height;
  return true;
}

ID3D11Texture2D* GpuNv12::shrink(const RECT& area, UINT width, UINT height, bool visual_alone) {
  if (!shaded_ || drawn_ == nullptr || drawn_->resource == nullptr || width == 0 || height == 0 ||
      area.right <= area.left || area.bottom <= area.top || !ready_shrink(width, height)) {
    return nullptr;
  }
  if (visual_alone && drawn_visual_ != nullptr && placed_.under != 0) {
    // (Read as a picture set into its place - all of the picture: the layer is not read. The next
    // conversion places it as its own again.)
    Place alone = placed_;
    alone.under = 0;
    place(alone);
  }
  constexpr UINT kTriangle = 3;
  const Shrink wanted{.from_x = static_cast<float>(area.left),
                      .from_y = static_cast<float>(area.top),
                      .scale_x = static_cast<float>(area.right - area.left) / static_cast<float>(width),
                      .scale_y = static_cast<float>(area.bottom - area.top) / static_cast<float>(height)};
  context_->UpdateSubresource(shrink_buffer_.Get(), 0, nullptr, &wanted, 0, 0);
  const D3D11_VIEWPORT whole{.TopLeftX = 0.0F,
                             .TopLeftY = 0.0F,
                             .Width = static_cast<float>(width),
                             .Height = static_cast<float>(height),
                             .MinDepth = 0.0F,
                             .MaxDepth = 1.0F};
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->IASetInputLayout(nullptr);
  context_->VSSetShader(cover_.Get(), nullptr, 0);
  context_->RSSetState(rasterizer_.Get());
  const std::array<ID3D11ShaderResourceView*, 2> pictures{
      drawn_->resource.Get(), drawn_visual_ != nullptr ? drawn_visual_->resource.Get() : nullptr};
  context_->PSSetShaderResources(0, static_cast<UINT>(pictures.size()), pictures.data());
  const std::array<ID3D11Buffer*, 2> buffers{place_buffer_.Get(), shrink_buffer_.Get()};
  context_->PSSetConstantBuffers(0, static_cast<UINT>(buffers.size()), buffers.data());
  context_->PSSetSamplers(0, 1, smooth_.GetAddressOf());
  context_->OMSetRenderTargets(1, small_view_.GetAddressOf(), nullptr);
  context_->RSSetViewports(1, &whole);
  context_->PSSetShader(shrunk_.Get(), nullptr, 0);
  context_->Draw(kTriangle, 0);
  constexpr std::array<ID3D11ShaderResourceView*, 2> kNone{nullptr, nullptr};
  context_->OMSetRenderTargets(0, nullptr, nullptr);
  context_->PSSetShaderResources(0, static_cast<UINT>(kNone.size()), kNone.data());
  return small_.Get();
}

// The video processor: it returns when the conversion is done.
ID3D11Texture2D* GpuNv12::process(const Input& input) {
  const Output& output = outputs_.at(next_output_);
  next_output_ = (next_output_ + 1) % kOutputs;
  D3D11_VIDEO_PROCESSOR_STREAM stream{};
  stream.Enable = TRUE;
  stream.pInputSurface = input.view.Get();
  if (video_context_->VideoProcessorBlt(processor_.Get(), output.view.Get(), 0, 1, &stream) < 0) {
    (void)fail("The video processor could not convert the picture.");
    return nullptr;
  }
  return output.texture.Get();
}

}  // namespace foc::video
