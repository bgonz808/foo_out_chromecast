// Can a small shader on the graphics card's 3D engine replace the video processor's
// conversion to NV12? A measurement, run only when asked:
//
//     FOC_CONVERT_AB=1 foc_tests convert_by_shader
//
// The same test picture three ways - the video processor (set up as gpu_nv12.cpp sets
// it), a pixel shader drawing into the NV12 texture's two planes, and the processor's
// own conversion (nv12.h) - compared value by value; and the shader's cost, whole and in
// parts, measured as test_convert_regions.cpp measures the video processor's.
#include <Windows.h>

#include <d3d11_3.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "core/video/encode/nv12.h"
#include "testing.h"

namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

constexpr UINT kWidth = 1920;
constexpr UINT kHeight = 1080;
constexpr UINT kRate = 60;

// One triangle covering the target; brightness per pixel; colour per 2x2 block, from
// the block's average - nv12.h's arithmetic (BT.709, limited range).
constexpr std::string_view kShaders = R"(
Texture2D<float4> picture : register(t0);

float4 cover(uint id : SV_VertexID) : SV_Position {
  float2 corner = float2((id << 1) & 2, id & 2);
  return float4(corner * float2(2, -2) + float2(-1, 1), 0, 1);
}

static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);

float brightness(float4 position : SV_Position) : SV_Target {
  float3 colour = picture.Load(int3(position.xy, 0)).rgb;
  return (16.0 + 219.0 * dot(colour, kLuma)) / 255.0;
}

float2 colour(float4 position : SV_Position) : SV_Target {
  int2 at = int2(position.xy) * 2;
  float3 block = (picture.Load(int3(at, 0)).rgb + picture.Load(int3(at + int2(1, 0), 0)).rgb +
                  picture.Load(int3(at + int2(0, 1), 0)).rgb + picture.Load(int3(at + int2(1, 1), 0)).rgb) * 0.25;
  float luma = dot(block, kLuma);
  return float2((128.0 + 224.0 * (block.b - luma) / 1.8556) / 255.0,
                (128.0 + 224.0 * (block.r - luma) / 1.5748) / 255.0);
}
)";

std::string environment(const char* name) {
  constexpr DWORD kLongest = 256;
  std::array<char, kLongest> text{};
  const DWORD length = GetEnvironmentVariableA(name, text.data(), kLongest);
  return length == 0 || length >= kLongest ? std::string() : std::string(text.data(), length);
}

double micros(Clock::duration span) {
  return std::chrono::duration<double, std::micro>(span).count();
}

// A test picture: smooth gradients, hard edges and noise, 0xFFRRGGBB.
std::vector<std::uint32_t> test_picture() {
  constexpr std::uint32_t kOpaque = 0xFF000000U;
  constexpr std::uint32_t kByte = 0xFFU;
  constexpr std::uint32_t kStripe = 64;
  constexpr std::uint32_t kMultiplier = 1664525U;
  constexpr std::uint32_t kIncrement = 1013904223U;
  constexpr std::uint32_t kRedShift = 16;
  constexpr std::uint32_t kGreenShift = 8;
  constexpr std::uint32_t kNoiseShift = 24;
  std::vector<std::uint32_t> pixels(static_cast<std::size_t>(kWidth) * kHeight);
  std::uint32_t noise = 1;
  for (std::uint32_t row = 0; row < kHeight; ++row) {
    for (std::uint32_t column = 0; column < kWidth; ++column) {
      noise = (noise * kMultiplier) + kIncrement;
      const std::uint32_t red = (column * kByte / kWidth) & kByte;
      const std::uint32_t green =
          ((column / kStripe) % 2 == 0 ? row * kByte / kHeight : kByte - (row * kByte / kHeight));
      const std::uint32_t blue = (noise >> kNoiseShift) & kByte;
      pixels.at((static_cast<std::size_t>(row) * kWidth) + column) =
          kOpaque | (red << kRedShift) | (green << kGreenShift) | blue;
    }
  }
  return pixels;
}

struct Gpu {
  ComPtr<ID3D11Device3> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<ID3D11VideoDevice> video;
  ComPtr<ID3D11VideoContext> video_context;
  ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
  ComPtr<ID3D11VideoProcessor> processor;
  ComPtr<ID3D11Texture2D> input;
  ComPtr<ID3D11ShaderResourceView> input_resource;
  ComPtr<ID3D11VideoProcessorInputView> input_view;
  ComPtr<ID3D11Texture2D> by_processor;
  ComPtr<ID3D11VideoProcessorOutputView> processor_view;
  ComPtr<ID3D11Texture2D> by_shader;
  ComPtr<ID3D11RenderTargetView1> brightness_target;
  ComPtr<ID3D11RenderTargetView1> colour_target;
  ComPtr<ID3D11RenderTargetView> brightness_view;  // the same, as OMSetRenderTargets takes them
  ComPtr<ID3D11RenderTargetView> colour_view;
  ComPtr<ID3D11VertexShader> cover;
  ComPtr<ID3D11PixelShader> brightness;
  ComPtr<ID3D11PixelShader> colour;
  ComPtr<ID3D11RasterizerState> scissored;
  ComPtr<ID3D11Texture2D> readable;
  ComPtr<ID3D11Query> done;

  [[nodiscard]] static ComPtr<ID3DBlob> compiled(const char* entry, const char* target) {
    ComPtr<ID3DBlob> code;
    ComPtr<ID3DBlob> errors;
    if (D3DCompile(kShaders.data(), kShaders.size(), "convert", nullptr, nullptr, entry, target,
                   D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors) < 0) {
      if (errors != nullptr) {
        std::cout << "  "
                  << std::string_view(static_cast<const char*>(errors->GetBufferPointer()),
                                      errors->GetBufferSize())
                  << '\n';
      }
      return nullptr;
    }
    return code;
  }

  bool make(std::span<const std::uint32_t> picture) {
    constexpr std::array<D3D_FEATURE_LEVEL, 2> kLevels{D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    ComPtr<ID3D11Device> basic;
    if (D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                          static_cast<UINT>(D3D11_CREATE_DEVICE_VIDEO_SUPPORT) |
                              static_cast<UINT>(D3D11_CREATE_DEVICE_BGRA_SUPPORT),
                          kLevels.data(), static_cast<UINT>(kLevels.size()), D3D11_SDK_VERSION, &basic,
                          nullptr, &context) < 0 ||
        basic.As(&device) < 0 || basic.As(&video) < 0 || context.As(&video_context) < 0) {
      return false;
    }
    // The picture.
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
    const D3D11_SUBRESOURCE_DATA initial{.pSysMem = picture.data(),
                                         .SysMemPitch = kWidth * static_cast<UINT>(sizeof(std::uint32_t)),
                                         .SysMemSlicePitch = 0};
    if (device->CreateTexture2D(&description, &initial, &input) < 0 ||
        device->CreateShaderResourceView(input.Get(), nullptr, &input_resource) < 0) {
      return false;
    }
    // The video processor, as gpu_nv12.cpp.
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputFrameRate = DXGI_RATIONAL{.Numerator = kRate, .Denominator = 1};
    content.InputWidth = kWidth;
    content.InputHeight = kHeight;
    content.OutputFrameRate = DXGI_RATIONAL{.Numerator = kRate, .Denominator = 1};
    content.OutputWidth = kWidth;
    content.OutputHeight = kHeight;
    content.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC as_input{};
    as_input.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    if (video->CreateVideoProcessorEnumerator(&content, &enumerator) < 0 ||
        video->CreateVideoProcessor(enumerator.Get(), 0, &processor) < 0 ||
        video->CreateVideoProcessorInputView(input.Get(), enumerator.Get(), &as_input, &input_view) < 0) {
      return false;
    }
    video_context->VideoProcessorSetStreamFrameFormat(processor.Get(), 0,
                                                      D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    video_context->VideoProcessorSetStreamAutoProcessingMode(processor.Get(), 0, FALSE);
    if (ComPtr<ID3D11VideoContext1> newer; video_context.As(&newer) >= 0) {
      newer->VideoProcessorSetStreamColorSpace1(processor.Get(), 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
      newer->VideoProcessorSetOutputColorSpace1(processor.Get(), DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    }
    // The two NV12 pictures, and one the processor can read.
    description.Format = DXGI_FORMAT_NV12;
    description.BindFlags = D3D11_BIND_RENDER_TARGET;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC as_output{};
    as_output.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (device->CreateTexture2D(&description, nullptr, &by_processor) < 0 ||
        video->CreateVideoProcessorOutputView(by_processor.Get(), enumerator.Get(), &as_output,
                                              &processor_view) < 0 ||
        device->CreateTexture2D(&description, nullptr, &by_shader) < 0) {
      return false;
    }
    D3D11_RENDER_TARGET_VIEW_DESC1 plane{};
    plane.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    plane.Format = DXGI_FORMAT_R8_UNORM;
    plane.Texture2D.PlaneSlice = 0;  // NOLINT(cppcoreguidelines-pro-type-union-access): Direct3D's own union
    if (device->CreateRenderTargetView1(by_shader.Get(), &plane, &brightness_target) < 0) {
      std::cout << "  the NV12 texture's brightness plane cannot be drawn into\n";
      return false;
    }
    plane.Format = DXGI_FORMAT_R8G8_UNORM;
    plane.Texture2D.PlaneSlice = 1;  // NOLINT(cppcoreguidelines-pro-type-union-access): Direct3D's own union
    if (device->CreateRenderTargetView1(by_shader.Get(), &plane, &colour_target) < 0) {
      std::cout << "  the NV12 texture's colour plane cannot be drawn into\n";
      return false;
    }
    if (brightness_target.As(&brightness_view) < 0 || colour_target.As(&colour_view) < 0) {
      return false;
    }
    description.BindFlags = 0;
    description.Usage = D3D11_USAGE_STAGING;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (device->CreateTexture2D(&description, nullptr, &readable) < 0) {
      return false;
    }
    // The shaders.
    const ComPtr<ID3DBlob> cover_code = compiled("cover", "vs_5_0");
    const ComPtr<ID3DBlob> brightness_code = compiled("brightness", "ps_5_0");
    const ComPtr<ID3DBlob> colour_code = compiled("colour", "ps_5_0");
    if (cover_code == nullptr || brightness_code == nullptr || colour_code == nullptr ||
        device->CreateVertexShader(cover_code->GetBufferPointer(), cover_code->GetBufferSize(), nullptr,
                                   &cover) < 0 ||
        device->CreatePixelShader(brightness_code->GetBufferPointer(), brightness_code->GetBufferSize(),
                                  nullptr, &brightness) < 0 ||
        device->CreatePixelShader(colour_code->GetBufferPointer(), colour_code->GetBufferSize(), nullptr,
                                  &colour) < 0) {
      return false;
    }
    const D3D11_RASTERIZER_DESC raster{.FillMode = D3D11_FILL_SOLID,
                                       .CullMode = D3D11_CULL_NONE,
                                       .FrontCounterClockwise = FALSE,
                                       .DepthBias = 0,
                                       .DepthBiasClamp = 0.0F,
                                       .SlopeScaledDepthBias = 0.0F,
                                       .DepthClipEnable = TRUE,
                                       .ScissorEnable = TRUE,
                                       .MultisampleEnable = FALSE,
                                       .AntialiasedLineEnable = FALSE};
    D3D11_QUERY_DESC query{};
    query.Query = D3D11_QUERY_EVENT;
    return device->CreateRasterizerState(&raster, &scissored) >= 0 && device->CreateQuery(&query, &done) >= 0;
  }

  [[nodiscard]] bool by_the_processor() const {
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = input_view.Get();
    return video_context->VideoProcessorBlt(processor.Get(), processor_view.Get(), 0, 1, &stream) >= 0;
  }

  // `part` of the picture into the same part of the shader's NV12 picture (even edges).
  void by_the_shader(const RECT& part) const {
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetInputLayout(nullptr);
    context->VSSetShader(cover.Get(), nullptr, 0);
    context->RSSetState(scissored.Get());
    context->PSSetShaderResources(0, 1, input_resource.GetAddressOf());

    context->OMSetRenderTargets(1, brightness_view.GetAddressOf(), nullptr);
    const D3D11_VIEWPORT whole{.TopLeftX = 0,
                               .TopLeftY = 0,
                               .Width = static_cast<float>(kWidth),
                               .Height = static_cast<float>(kHeight),
                               .MinDepth = 0,
                               .MaxDepth = 1};
    context->RSSetViewports(1, &whole);
    context->RSSetScissorRects(1, &part);
    context->PSSetShader(brightness.Get(), nullptr, 0);
    context->Draw(3, 0);

    context->OMSetRenderTargets(1, colour_view.GetAddressOf(), nullptr);
    const D3D11_VIEWPORT half{.TopLeftX = 0,
                              .TopLeftY = 0,
                              .Width = static_cast<float>(kWidth) / 2.0F,
                              .Height = static_cast<float>(kHeight) / 2.0F,
                              .MinDepth = 0,
                              .MaxDepth = 1};
    const RECT half_part{
        .left = part.left / 2, .top = part.top / 2, .right = part.right / 2, .bottom = part.bottom / 2};
    context->RSSetViewports(1, &half);
    context->RSSetScissorRects(1, &half_part);
    context->PSSetShader(colour.Get(), nullptr, 0);
    context->Draw(3, 0);
    context->OMSetRenderTargets(0, nullptr, nullptr);  // the encoder may take it now
  }

  void wait() const {
    context->End(done.Get());
    BOOL finished = FALSE;
    while (context->GetData(done.Get(), &finished, sizeof(finished), 0) != S_OK || finished == FALSE) {
      std::this_thread::yield();
    }
  }

  // An NV12 picture's bytes: the brightness rows, then the colour rows.
  [[nodiscard]] std::vector<std::byte> bytes_of(ID3D11Texture2D* picture) const {
    std::vector<std::byte> out(foc::video::nv12_bytes(kWidth, kHeight));
    context->CopyResource(readable.Get(), picture);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (context->Map(readable.Get(), 0, D3D11_MAP_READ, 0, &mapped) < 0) {
      return {};
    }
    const std::span<const std::byte> rows(
        static_cast<const std::byte*>(mapped.pData),
        static_cast<std::size_t>(mapped.RowPitch) * (kHeight + (kHeight / 2)));
    for (std::size_t row = 0; row < kHeight + (kHeight / 2); ++row) {
      const auto from = rows.subspan(row * mapped.RowPitch, kWidth);
      std::ranges::copy(from, out.begin() + static_cast<std::ptrdiff_t>(row * kWidth));
    }
    context->Unmap(readable.Get(), 0);
    return out;
  }
};

// How far apart two NV12 pictures are: the largest difference in brightness and in
// colour, and how many values differ by more than one.
void compare(std::string_view what, std::span<const std::byte> first, std::span<const std::byte> second) {
  const std::size_t luma = static_cast<std::size_t>(kWidth) * kHeight;
  int largest_luma = 0;
  int largest_colour = 0;
  std::size_t over_one = 0;
  for (std::size_t index = 0; index < first.size() && index < second.size(); ++index) {
    const int apart = std::abs(static_cast<int>(first[index]) - static_cast<int>(second[index]));
    (index < luma ? largest_luma : largest_colour) =
        std::max(index < luma ? largest_luma : largest_colour, apart);
    over_one += apart > 1 ? 1 : 0;
  }
  std::cout << "  " << what << ": brightness at most " << largest_luma << " apart, colour at most "
            << largest_colour << "; " << over_one << " of " << first.size() << " values more than 1 apart\n";
}

struct Part {
  const char* name;
  RECT rect;
};

FOC_TEST(convert_by_shader) {
  if (environment("FOC_CONVERT_AB").empty()) {
    std::cout << "  (FOC_CONVERT_AB not set: skipped)\n";
    return;  // a measurement: only when asked
  }
  const std::vector<std::uint32_t> picture = test_picture();
  Gpu gpu;
  FOC_CHECK(gpu.make(picture));
  if (gpu.done == nullptr) {
    return;
  }
  constexpr RECT kWhole{.left = 0, .top = 0, .right = kWidth, .bottom = kHeight};
  FOC_CHECK(gpu.by_the_processor());
  gpu.by_the_shader(kWhole);
  const std::vector<std::byte> processor = gpu.bytes_of(gpu.by_processor.Get());
  const std::vector<std::byte> shader = gpu.bytes_of(gpu.by_shader.Get());
  std::vector<std::byte> in_memory(foc::video::nv12_bytes(kWidth, kHeight));
  foc::video::bgra_to_nv12_plain(picture, kWidth, kHeight, in_memory);
  compare("shader vs in memory (nv12.h)", shader, in_memory);
  compare("video processor vs in memory", processor, in_memory);
  compare("shader vs video processor", shader, processor);

  const std::array<Part, 3> parts{{
      {.name = "whole 1920x1080", .rect = kWhole},
      {.name = "visualizer 1800x640", .rect = RECT{.left = 60, .top = 60, .right = 1860, .bottom = 700}},
      {.name = "times and bar 1520x100",
       .rect = RECT{.left = 340, .top = 970, .right = 1860, .bottom = 1070}},
  }};
  constexpr int kWarm = 60;
  constexpr int kRuns = 600;
  constexpr double kThousand = 1000.0;
  for (const Part& part : parts) {
    for (int index = 0; index < kWarm; ++index) {
      gpu.by_the_shader(part.rect);
    }
    gpu.wait();
    std::vector<double> inside_call;
    std::vector<double> until_done;
    std::uint64_t cycles = 0;
    for (int index = 0; index < kRuns; ++index) {
      ULONG64 before = 0;
      ULONG64 after = 0;
      const Clock::time_point start = Clock::now();
      QueryThreadCycleTime(GetCurrentThread(), &before);
      gpu.by_the_shader(part.rect);
      QueryThreadCycleTime(GetCurrentThread(), &after);
      const Clock::time_point called = Clock::now();
      gpu.wait();
      cycles += after - before;
      inside_call.push_back(micros(called - start));
      until_done.push_back(micros(Clock::now() - start));
    }
    const Clock::time_point start = Clock::now();
    for (int index = 0; index < kRuns; ++index) {
      gpu.by_the_shader(part.rect);
    }
    gpu.wait();
    const double each = micros(Clock::now() - start) / kRuns;
    std::ranges::sort(inside_call);
    std::ranges::sort(until_done);
    const auto median = [](const std::vector<double>& values) { return values.at(values.size() / 2); };
    std::cout << "  shader, " << part.name << ": " << (static_cast<double>(cycles) / kRuns / kThousand)
              << " k cycles in the calls, " << median(inside_call) << " us in them, until done "
              << median(until_done) << " us, one after another " << each << " us each\n";
  }
}

}  // namespace
