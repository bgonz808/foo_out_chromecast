#include "gpu_nv12.h"

#include <Windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstddef>
#include <string>
#include <utility>

namespace foc::video {

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kFree = 0;  // shared_pictures.h's keys
constexpr UINT kFilled = 1;
// The writer holds a texture only while it queues one copy: never long.
constexpr DWORD kWriterWaitMs = 4;
constexpr UINT kRate = 60;  // a hint for the processor; it converts single pictures

}  // namespace

GpuNv12::GpuNv12(ID3D11Device& device, std::uint32_t width, std::uint32_t height)
    : device_(&device), width_(width), height_(height) {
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

// A processor from `input` pictures to NV12, and its output textures.
bool GpuNv12::ready(DXGI_FORMAT input) {
  if (processor_ != nullptr && input == input_format_) {
    return true;
  }
  processor_.Reset();
  enumerator_.Reset();
  outputs_ = {};
  inputs_ = {};
  ring_.reset();
  local_ = {};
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
  UINT support = 0;
  if (enumerator_->CheckVideoProcessorFormat(input, &support) < 0 ||
      (support & static_cast<UINT>(D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT)) == 0 ||
      enumerator_->CheckVideoProcessorFormat(DXGI_FORMAT_NV12, &support) < 0 ||
      (support & static_cast<UINT>(D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)) == 0) {
    return fail("The video processor does not convert this picture format to NV12.");
  }
  if (video_->CreateVideoProcessor(enumerator_.Get(), 0, processor_.GetAddressOf()) < 0) {
    return fail("The video processor could not be made.");
  }
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width_;
  description.Height = height_;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_NV12;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_RENDER_TARGET;
  D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC as_output{};
  as_output.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
  for (Output& output : outputs_) {
    if (device_->CreateTexture2D(&description, nullptr, output.texture.GetAddressOf()) < 0 ||
        video_->CreateVideoProcessorOutputView(output.texture.Get(), enumerator_.Get(), &as_output,
                                               output.view.GetAddressOf()) < 0) {
      processor_.Reset();
      return fail("The NV12 pictures could not be made.");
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
  Input& input = inputs_.at(picture.slot);
  if (input.view != nullptr) {
    return true;
  }
  ComPtr<ID3D11Device1> device;
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  void** const opened = reinterpret_cast<void**>(input.texture.GetAddressOf());
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (device_.As(&device) < 0 ||
      device->OpenSharedResource1(ring_->handles.at(picture.slot), IID_ID3D11Texture2D, opened) < 0 ||
      input.texture.As(&input.lock) < 0) {
    input = {};
    return fail("The shared picture could not be opened on the encoder's graphics card.");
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
  ID3D11Texture2D* converted = blt(input.view.Get());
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
  if (!ready(description.Format)) {
    return nullptr;
  }
  if (local_.texture.Get() != &picture || local_.view == nullptr) {
    local_ = {};
    local_.texture = &picture;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC as_input{};
    as_input.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    if (video_->CreateVideoProcessorInputView(&picture, enumerator_.Get(), &as_input,
                                              local_.view.GetAddressOf()) < 0) {
      local_ = {};
      (void)fail("The video processor does not take the picture.");
      return nullptr;
    }
  }
  return blt(local_.view.Get());
}

ID3D11Texture2D* GpuNv12::blt(ID3D11VideoProcessorInputView* input) {
  const Output& output = outputs_.at(next_output_);
  next_output_ = (next_output_ + 1) % kOutputs;
  D3D11_VIDEO_PROCESSOR_STREAM stream{};
  stream.Enable = TRUE;
  stream.pInputSurface = input;
  if (video_context_->VideoProcessorBlt(processor_.Get(), output.view.Get(), 0, 1, &stream) < 0) {
    (void)fail("The video processor could not convert the picture.");
    return nullptr;
  }
  return output.texture.Get();
}

}  // namespace foc::video
