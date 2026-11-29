// What makes handing a picture on the graphics card to the hardware encoder cost the
// calling thread? A measurement, run only when asked:
//
//     FOC_HANDOVER_AB=1 foc_tests encoder_hand_over
//
// Measured in the pipeline (Intel, 1080p60): ProcessInput keeps the picture thread busy
// ~0.5 ms a frame (~1.4 M cycles). Here the encoder is started as the pipeline starts it
// and given 1080p NV12 textures at 60 a second, four in turn as gpu_nv12.cpp hands them
// out, made with different bind flags (the encoder may copy a texture it cannot take as
// it is): per variant, the medians of the hand-over's steps and of the cycles in it.
#include <Windows.h>

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "core/video/encode/nv12.h"
#include "core/video/encode/video_encoder.h"
#include "testing.h"

namespace {

using foc::video::EncodedFrame;
using foc::video::HandOver;
using foc::video::VideoEncoder;
using Microsoft::WRL::ComPtr;

constexpr std::uint32_t kWidth = 1920;
constexpr std::uint32_t kHeight = 1080;
constexpr std::uint32_t kRate = 60;
constexpr std::size_t kTextures = 4;

std::string environment(const char* name) {
  constexpr DWORD kLongest = 256;
  std::array<char, kLongest> text{};
  const DWORD length = GetEnvironmentVariableA(name, text.data(), kLongest);
  return length == 0 || length >= kLongest ? std::string() : std::string(text.data(), length);
}

// A picture with something moving: a bright square `shift` pixels along.
std::vector<std::byte> nv12_picture(std::uint32_t shift) {
  constexpr std::uint32_t kGround = 0xFF203040U;
  constexpr std::uint32_t kSquare = 0xFFE0C080U;
  constexpr std::uint32_t kSide = 200;
  constexpr std::uint32_t kTop = 400;
  std::vector<std::uint32_t> pixels(static_cast<std::size_t>(kWidth) * kHeight, kGround);
  for (std::uint32_t row = kTop; row < kTop + kSide; ++row) {
    for (std::uint32_t column = shift; column < shift + kSide && column < kWidth; ++column) {
      pixels.at((static_cast<std::size_t>(row) * kWidth) + column) = kSquare;
    }
  }
  std::vector<std::byte> out(foc::video::nv12_bytes(kWidth, kHeight));
  foc::video::bgra_to_nv12(pixels, kWidth, kHeight, out);
  return out;
}

struct Variant {
  const char* name = nullptr;
  UINT bind = 0;
  bool low_latency = true;  // as the pipeline asks (CODECAPI_AVLowLatencyMode)
};

// Hands `kFrames` pictures over at 60 a second; prints the steps' medians.
void measure(VideoEncoder& encoder, const Variant& variant) {
  ID3D11Device* device = encoder.device();
  std::array<ComPtr<ID3D11Texture2D>, kTextures> textures;
  for (std::size_t index = 0; index < kTextures; ++index) {
    const std::vector<std::byte> picture = nv12_picture(static_cast<std::uint32_t>(index * 37));
    D3D11_TEXTURE2D_DESC description{};
    description.Width = kWidth;
    description.Height = kHeight;
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = DXGI_FORMAT_NV12;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = variant.bind;
    const D3D11_SUBRESOURCE_DATA initial{
        .pSysMem = picture.data(), .SysMemPitch = kWidth, .SysMemSlicePitch = 0};
    if (device->CreateTexture2D(&description, &initial, &textures.at(index)) < 0) {
      std::cout << "  " << variant.name << ": the device will not make such a texture\n";
      return;
    }
  }
  HANDLE timer =
      CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  constexpr int kFrames = 360;
  constexpr int kWarm = 60;
  constexpr LONGLONG kFrameTicks = -10000000LL / kRate;  // relative, 100 ns units
  std::vector<std::uint32_t> give;
  std::vector<std::uint32_t> kcycles;
  std::vector<std::uint32_t> wait;
  std::vector<EncodedFrame> out;
  for (int frame = 0; frame < kFrames; ++frame) {
    if (timer != nullptr) {
      const LARGE_INTEGER due{.QuadPart = kFrameTicks};
      SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
      WaitForSingleObject(timer, INFINITE);
    }
    out.clear();
    if (!encoder.encode(*textures.at(static_cast<std::size_t>(frame) % kTextures).Get(), frame == 0, out)) {
      std::cout << "  " << variant.name << ": the encoder failed: " << encoder.problem() << '\n';
      break;
    }
    if (frame >= kWarm) {
      const HandOver steps = encoder.last_hand_over();
      give.push_back(steps.give_us);
      kcycles.push_back(steps.give_kcycles);
      wait.push_back(steps.wait_us);
    }
  }
  if (timer != nullptr) {
    CloseHandle(timer);
  }
  const auto median = [](std::vector<std::uint32_t> values) {
    if (values.empty()) {
      return std::uint32_t{0};
    }
    std::ranges::sort(values);
    return values.at(values.size() / 2);
  };
  std::cout << "  " << variant.name << ": giving " << median(give) << " us (" << median(kcycles)
            << " k cycles busy), waiting to be asked " << median(wait) << " us\n";
}

FOC_TEST(encoder_hand_over) {
  if (environment("FOC_HANDOVER_AB").empty()) {
    std::cout << "  (FOC_HANDOVER_AB not set: skipped)\n";
    return;
  }
  constexpr std::uint32_t kKbps = 8000;
  constexpr std::uint32_t kEffort = 50;
  const std::array<Variant, 6> variants{{
      {.name = "render target (as now)", .bind = D3D11_BIND_RENDER_TARGET},
      {.name = "render target, low latency off", .bind = D3D11_BIND_RENDER_TARGET, .low_latency = false},
      {.name = "render target + video encoder",
       .bind = static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_VIDEO_ENCODER)},
      {.name = "render target + shader resource",
       .bind = static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE)},
      {.name = "video encoder only", .bind = D3D11_BIND_VIDEO_ENCODER},
      {.name = "render target, low latency off (again)",
       .bind = D3D11_BIND_RENDER_TARGET,
       .low_latency = false},
  }};
  for (const Variant& variant : variants) {
    VideoEncoder encoder;  // a fresh encoder each: nothing it learned carries over
    VideoEncoder::Setup setup;
    setup.width = kWidth;
    setup.height = kHeight;
    setup.frames_per_second = kRate;
    setup.settings.kbps = kKbps;
    setup.settings.effort = kEffort;
    setup.settings.keyframe_seconds = 2;
    setup.settings.low_latency = variant.low_latency;
    setup.on_gpu = true;
    if (!encoder.start(setup) || encoder.device() == nullptr) {
      std::cout << "  (no hardware encoder on a graphics card here: skipped)\n";
      return;
    }
    measure(encoder, variant);
    std::vector<EncodedFrame> rest;
    encoder.finish(rest);
  }
}

}  // namespace
