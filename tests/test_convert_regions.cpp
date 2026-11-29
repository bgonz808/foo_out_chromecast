// Is converting only part of the picture to NV12 cheaper? A measurement, not a check,
// run only when asked:
//
//     FOC_CONVERT_AB=1 foc_tests convert_regions
//
// For the whole 1920x1080 picture and for parts of it (the visualizer's place in the
// layout, a strip, a small square), with the video processor set up as gpu_nv12.cpp sets
// it: the processor's time inside one conversion with nothing queued (as each frame
// converts), one conversion's time until the graphics card has done it, and conversions
// one after another. And whether a conversion of a part leaves the rest of the NV12
// picture as it was (else converting parts cannot work at all).
#include <Windows.h>

#include <d3d11_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "testing.h"

namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

constexpr UINT kWidth = 1920;
constexpr UINT kHeight = 1080;
constexpr UINT kRate = 60;

std::string environment(const char* name) {
  constexpr DWORD kLongest = 256;
  std::array<char, kLongest> text{};
  const DWORD length = GetEnvironmentVariableA(name, text.data(), kLongest);
  return length == 0 || length >= kLongest ? std::string() : std::string(text.data(), length);
}

double micros(Clock::duration span) {
  return std::chrono::duration<double, std::micro>(span).count();
}

struct Converter {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<ID3D11VideoDevice> video;
  ComPtr<ID3D11VideoContext> video_context;
  ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
  ComPtr<ID3D11VideoProcessor> processor;
  ComPtr<ID3D11Texture2D> input;
  ComPtr<ID3D11RenderTargetView> input_target;
  ComPtr<ID3D11VideoProcessorInputView> input_view;
  ComPtr<ID3D11Texture2D> output;
  ComPtr<ID3D11VideoProcessorOutputView> output_view;
  ComPtr<ID3D11Texture2D> readable;
  ComPtr<ID3D11Query> done;

  bool make() {
    constexpr std::array<D3D_FEATURE_LEVEL, 2> kLevels{D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    if (D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                          static_cast<UINT>(D3D11_CREATE_DEVICE_VIDEO_SUPPORT) |
                              static_cast<UINT>(D3D11_CREATE_DEVICE_BGRA_SUPPORT),
                          kLevels.data(), static_cast<UINT>(kLevels.size()), D3D11_SDK_VERSION, &device,
                          nullptr, &context) < 0 ||
        device.As(&video) < 0 || context.As(&video_context) < 0) {
      return false;
    }
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputFrameRate = DXGI_RATIONAL{.Numerator = kRate, .Denominator = 1};
    content.InputWidth = kWidth;
    content.InputHeight = kHeight;
    content.OutputFrameRate = DXGI_RATIONAL{.Numerator = kRate, .Denominator = 1};
    content.OutputWidth = kWidth;
    content.OutputHeight = kHeight;
    content.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    if (video->CreateVideoProcessorEnumerator(&content, &enumerator) < 0 ||
        video->CreateVideoProcessor(enumerator.Get(), 0, &processor) < 0) {
      return false;
    }
    D3D11_TEXTURE2D_DESC description{};
    description.Width = kWidth;
    description.Height = kHeight;
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags =
        static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC as_input{};
    as_input.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    if (device->CreateTexture2D(&description, nullptr, &input) < 0 ||
        device->CreateRenderTargetView(input.Get(), nullptr, &input_target) < 0 ||
        video->CreateVideoProcessorInputView(input.Get(), enumerator.Get(), &as_input, &input_view) < 0) {
      return false;
    }
    description.Format = DXGI_FORMAT_NV12;
    description.BindFlags = D3D11_BIND_RENDER_TARGET;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC as_output{};
    as_output.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (device->CreateTexture2D(&description, nullptr, &output) < 0 ||
        video->CreateVideoProcessorOutputView(output.Get(), enumerator.Get(), &as_output, &output_view) < 0) {
      return false;
    }
    description.BindFlags = 0;
    description.Usage = D3D11_USAGE_STAGING;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (device->CreateTexture2D(&description, nullptr, &readable) < 0) {
      return false;
    }
    D3D11_QUERY_DESC query{};
    query.Query = D3D11_QUERY_EVENT;
    if (device->CreateQuery(&query, &done) < 0) {
      return false;
    }
    // As gpu_nv12.cpp.
    video_context->VideoProcessorSetStreamFrameFormat(processor.Get(), 0,
                                                      D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    video_context->VideoProcessorSetStreamAutoProcessingMode(processor.Get(), 0, FALSE);
    if (ComPtr<ID3D11VideoContext1> newer; video_context.As(&newer) >= 0) {
      newer->VideoProcessorSetStreamColorSpace1(processor.Get(), 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
      newer->VideoProcessorSetOutputColorSpace1(processor.Get(), DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    }
    return true;
  }

  void fill(float grey) const {
    const std::array<float, 4> colour{grey, grey, grey, 1.0F};
    context->ClearRenderTargetView(input_target.Get(), colour.data());
  }

  // Converts `part` of the picture into the same part of the NV12 picture only.
  [[nodiscard]] bool convert(const RECT& part) const {
    video_context->VideoProcessorSetStreamSourceRect(processor.Get(), 0, TRUE, &part);
    video_context->VideoProcessorSetStreamDestRect(processor.Get(), 0, TRUE, &part);
    video_context->VideoProcessorSetOutputTargetRect(processor.Get(), TRUE, &part);
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = input_view.Get();
    return video_context->VideoProcessorBlt(processor.Get(), output_view.Get(), 0, 1, &stream) >= 0;
  }

  void wait() const {
    context->End(done.Get());
    BOOL finished = FALSE;
    while (context->GetData(done.Get(), &finished, sizeof(finished), 0) != S_OK || finished == FALSE) {
      std::this_thread::yield();
    }
  }

  // The NV12 picture's luma at (column, row).
  [[nodiscard]] std::uint8_t luma_at(UINT column, UINT row) const {
    context->CopyResource(readable.Get(), output.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (context->Map(readable.Get(), 0, D3D11_MAP_READ, 0, &mapped) < 0) {
      return 0;
    }
    const std::span<const std::uint8_t> rows(static_cast<const std::uint8_t*>(mapped.pData),
                                             static_cast<std::size_t>(mapped.RowPitch) * kHeight);
    const std::uint8_t value = rows[(static_cast<std::size_t>(row) * mapped.RowPitch) + column];
    context->Unmap(readable.Get(), 0);
    return value;
  }
};

struct Part {
  const char* name;
  RECT rect;
};

FOC_TEST(convert_regions) {
  if (environment("FOC_CONVERT_AB").empty()) {
    std::cout << "  (FOC_CONVERT_AB not set: skipped)\n";
    return;  // a measurement: only when asked
  }
  Converter converter;
  FOC_CHECK(converter.make());
  if (converter.processor == nullptr) {
    return;
  }
  // A part converted alone leaves the rest of the NV12 picture as it was.
  constexpr float kDark = 0.1F;
  constexpr float kLight = 0.9F;
  constexpr RECT kWhole{.left = 0, .top = 0, .right = kWidth, .bottom = kHeight};
  constexpr RECT kVisualizer{.left = 60, .top = 60, .right = 1860, .bottom = 700};
  converter.fill(kDark);
  FOC_CHECK(converter.convert(kWhole));
  converter.fill(kLight);
  FOC_CHECK(converter.convert(kVisualizer));
  constexpr UINT kInsideX = 900;
  constexpr UINT kInsideY = 300;
  constexpr UINT kOutsideX = 900;
  constexpr UINT kOutsideY = 900;
  const std::uint8_t inside = converter.luma_at(kInsideX, kInsideY);
  const std::uint8_t outside = converter.luma_at(kOutsideX, kOutsideY);
  std::cout << "  part converted: inside luma " << static_cast<int>(inside) << ", outside "
            << static_cast<int>(outside) << " (kept: the dark one)\n";
  FOC_CHECK(inside > outside);

  // The whole picture, the layout's parts, and shapes that tell area from height from
  // place apart (the first runs showed a 256x256 square costing the whole picture's time
  // and a 1520x100 strip a tenth of it).
  const std::array<Part, 10> parts{{
      {.name = "whole 1920x1080", .rect = kWhole},
      {.name = "visualizer 1800x640", .rect = kVisualizer},
      {.name = "times and bar 1520x100 (bottom)",
       .rect = RECT{.left = 340, .top = 970, .right = 1860, .bottom = 1070}},
      {.name = "1520x100 (middle)", .rect = RECT{.left = 340, .top = 490, .right = 1860, .bottom = 590}},
      {.name = "1920x100 (top)", .rect = RECT{.left = 0, .top = 0, .right = 1920, .bottom = 100}},
      {.name = "1520x200 (bottom)", .rect = RECT{.left = 340, .top = 870, .right = 1860, .bottom = 1070}},
      {.name = "1800x128 (top)", .rect = RECT{.left = 60, .top = 60, .right = 1860, .bottom = 188}},
      {.name = "1800x64 (top)", .rect = RECT{.left = 60, .top = 60, .right = 1860, .bottom = 124}},
      {.name = "256x100 (middle)", .rect = RECT{.left = 832, .top = 490, .right = 1088, .bottom = 590}},
      {.name = "256x256 (middle)", .rect = RECT{.left = 832, .top = 412, .right = 1088, .bottom = 668}},
  }};
  constexpr int kWarm = 60;
  constexpr int kRuns = 600;
  for (const Part& part : parts) {
    for (int index = 0; index < kWarm; ++index) {
      (void)converter.convert(part.rect);
    }
    converter.wait();
    // One at a time, as each frame converts: the processor's time inside the call (and
    // this thread's cycles in it: a call that waits by spinning burns them), and until
    // the card has done it.
    std::vector<double> inside_call;
    std::vector<double> until_done;
    std::uint64_t cycles = 0;
    for (int index = 0; index < kRuns; ++index) {
      ULONG64 before = 0;
      ULONG64 after = 0;
      const Clock::time_point start = Clock::now();
      QueryThreadCycleTime(GetCurrentThread(), &before);
      (void)converter.convert(part.rect);
      QueryThreadCycleTime(GetCurrentThread(), &after);
      const Clock::time_point called = Clock::now();
      converter.wait();
      cycles += after - before;
      inside_call.push_back(micros(called - start));
      until_done.push_back(micros(Clock::now() - start));
    }
    std::cout << "  " << part.name << ": " << (static_cast<double>(cycles) / kRuns / 1000.0)
              << " k cycles in the call\n";
    // One after another: the card's own rate.
    const Clock::time_point start = Clock::now();
    for (int index = 0; index < kRuns; ++index) {
      (void)converter.convert(part.rect);
    }
    converter.wait();
    const double each = micros(Clock::now() - start) / kRuns;
    std::ranges::sort(inside_call);
    std::ranges::sort(until_done);
    const auto median = [](const std::vector<double>& values) { return values.at(values.size() / 2); };
    std::cout << "  " << part.name << ": in the call " << median(inside_call) << " us, until done "
              << median(until_done) << " us, one after another " << each << " us each\n";
  }
}

}  // namespace
