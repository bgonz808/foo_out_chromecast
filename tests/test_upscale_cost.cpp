// What scaling a visualizer drawn smaller up into its place costs the graphics card
// (core/video/host/draw_scale.h; the conversion's Catmull-Rom, nv12_shaders.hlsl). A
// measurement, run only when asked:
//
//     FOC_UPSCALE_AB=1 foc_tests conversion_with_a_scaled_visualizer_costs
//
// The 2160p layout's conversion to NV12 with the visualizer's place (3600 x 1280) set in
// from a picture of its own size - read as it is - and from pictures drawn at 3/4 and 1/2
// of it each way, scaled up: the card's own time for each (timestamp queries), the median
// and the slowest tenth of 300 conversions.
#include <Windows.h>

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "core/video/gpu/gpu_nv12.h"
#include "testing.h"

namespace {

using Microsoft::WRL::ComPtr;

constexpr UINT kWidth = 3840;
constexpr UINT kHeight = 2160;
constexpr LONG kPlaceWidth = 3600;
constexpr LONG kPlaceHeight = 1280;
constexpr POINT kOrigin{.x = 120, .y = 760};

std::string environment(const char* name) {
  std::string value(MAX_PATH, '\0');
  const DWORD length = GetEnvironmentVariableA(name, value.data(), static_cast<DWORD>(value.size()));
  value.resize(length < value.size() ? length : 0);
  return value;
}

ComPtr<ID3D11Texture2D> picture(ID3D11Device& device, UINT width, UINT height) {
  std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width) * height);
  constexpr std::uint32_t kOpaque = 0xFF000000U;
  constexpr std::uint32_t kMix = 2654435761U;  // (a busy picture: no two neighbours alike)
  constexpr unsigned kDrop = 8;
  for (std::size_t at = 0; at < pixels.size(); ++at) {
    pixels.at(at) = kOpaque | static_cast<std::uint32_t>((at * kMix) >> kDrop);
  }
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags =
      static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
  const D3D11_SUBRESOURCE_DATA data{.pSysMem = pixels.data(),
                                    .SysMemPitch = static_cast<UINT>(width * sizeof(std::uint32_t)),
                                    .SysMemSlicePitch = 0};
  ComPtr<ID3D11Texture2D> texture;
  if (device.CreateTexture2D(&description, &data, texture.GetAddressOf()) < 0) {
    return nullptr;
  }
  return texture;
}

FOC_TEST(conversion_with_a_scaled_visualizer_costs) {
  if (environment("FOC_UPSCALE_AB").empty()) {
    std::cout << "  (FOC_UPSCALE_AB not set: skipped)\n";
    return;  // a measurement: only when asked
  }
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  if (D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                        static_cast<UINT>(D3D11_CREATE_DEVICE_VIDEO_SUPPORT) |
                            static_cast<UINT>(D3D11_CREATE_DEVICE_BGRA_SUPPORT),
                        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context) < 0) {
    std::cout << "  (no graphics card here: skipped)\n";
    return;
  }
  foc::video::GpuNv12 converter(*device.Get(), kWidth, kHeight);
  if (!converter.shades(DXGI_FORMAT_B8G8R8A8_UNORM)) {
    std::cout << "  (the 3D engine does not convert here: skipped)\n";
    return;
  }
  const ComPtr<ID3D11Texture2D> layout = picture(*device.Get(), kWidth, kHeight);
  struct Case {
    const char* name;
    UINT width;
    UINT height;
  };
  constexpr std::array<Case, 3> kCases{Case{.name = "whole (read as it is)", .width = 3600, .height = 1280},
                                       Case{.name = "3/4, scaled up", .width = 2700, .height = 960},
                                       Case{.name = "1/2, scaled up", .width = 1800, .height = 640}};
  const D3D11_QUERY_DESC disjoint_description{.Query = D3D11_QUERY_TIMESTAMP_DISJOINT, .MiscFlags = 0};
  const D3D11_QUERY_DESC stamp_description{.Query = D3D11_QUERY_TIMESTAMP, .MiscFlags = 0};
  ComPtr<ID3D11Query> disjoint;
  ComPtr<ID3D11Query> before;
  ComPtr<ID3D11Query> after;
  FOC_CHECK(device->CreateQuery(&disjoint_description, &disjoint) >= 0 &&
            device->CreateQuery(&stamp_description, &before) >= 0 &&
            device->CreateQuery(&stamp_description, &after) >= 0);
  if (layout == nullptr || disjoint == nullptr) {
    return;
  }
  constexpr int kRounds = 300;
  constexpr double kMicros = 1e6;
  for (const Case& tried : kCases) {
    const ComPtr<ID3D11Texture2D> visual = picture(*device.Get(), tried.width, tried.height);
    std::vector<double> micros;
    for (int round = 0; round < kRounds; ++round) {
      context->Begin(disjoint.Get());
      context->End(before.Get());
      const ID3D11Texture2D* converted = converter.convert(*layout.Get(), *visual.Get(), kOrigin,
                                                           SIZE{.cx = kPlaceWidth, .cy = kPlaceHeight});
      context->End(after.Get());
      context->End(disjoint.Get());
      FOC_CHECK(converted != nullptr);
      D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
      while (context->GetData(disjoint.Get(), &clock, sizeof(clock), 0) != S_OK) {
        YieldProcessor();
      }
      UINT64 start = 0;
      UINT64 end = 0;
      while (context->GetData(before.Get(), &start, sizeof(start), 0) != S_OK) {
        YieldProcessor();
      }
      while (context->GetData(after.Get(), &end, sizeof(end), 0) != S_OK) {
        YieldProcessor();
      }
      if (clock.Disjoint == FALSE && clock.Frequency != 0 && end > start) {
        micros.push_back(static_cast<double>(end - start) * kMicros / static_cast<double>(clock.Frequency));
      }
    }
    std::ranges::sort(micros);
    if (micros.empty()) {
      continue;
    }
    constexpr std::size_t kTenths = 10;
    constexpr std::size_t kNinth = 9;
    std::cout << "  " << tried.name << ": card time median " << micros.at(micros.size() / 2)
              << " us, slowest tenth " << micros.at(micros.size() * kNinth / kTenths) << " us ("
              << micros.size() << " conversions)\n";
  }
}

}  // namespace
