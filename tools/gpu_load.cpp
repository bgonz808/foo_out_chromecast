// gpu_load: a steady load on one graphics card's shader engine, for measuring how the cast's
// picture fares while the card is busy with other work - as on 2026-12-05, when the user's
// own visualizer and the desktop compositor tripled their work on the Iris Xe and the
// encoder there became ten times slower for 49 s. A compute shader over a 3840x2160 picture,
// `weight` rounds a pixel, given in batches that are each waited for (a fence, no polling),
// so that the card's queue never grows; `duty` percent of every 16 ms is spent so, the rest
// idle. Says at the end how long a batch took on the card.
//
//     gpu_load [VEN_xxxx] [weight] [seconds] [duty percent]
#include <Windows.h>

#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <span>
#include <string>
#include <string_view>

namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

constexpr UINT kWidth = 3840;
constexpr UINT kHeight = 2160;
constexpr UINT kGroup = 8;  // the shader's threads a group, each way
constexpr std::chrono::microseconds kPeriod{16667};

constexpr const char* kShader = R"(
RWTexture2D<float4> picture : register(u0);
[numthreads(8, 8, 1)]
void main(uint3 at : SV_DispatchThreadID) {
  float4 value = float4(at.x * 0.0003, at.y * 0.0005, 0.25, 1.0);
  [loop] for (uint round = 0; round < WEIGHT; ++round) {
    value = frac(value * 1.0001 + sin(value.yzwx) * 0.5);
  }
  picture[at.xy] = value;
}
)";

ComPtr<IDXGIAdapter1> adapter_of(std::uint32_t vendor) {
  ComPtr<IDXGIFactory1> factory;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  if (CreateDXGIFactory1(IID_IDXGIFactory1, reinterpret_cast<void**>(factory.GetAddressOf())) < 0) {
    return nullptr;
  }
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT index = 0; factory->EnumAdapters1(index, adapter.ReleaseAndGetAddressOf()) >= 0; ++index) {
    DXGI_ADAPTER_DESC1 description{};
    if (adapter->GetDesc1(&description) >= 0 && description.VendorId == vendor) {
      return adapter;
    }
  }
  return nullptr;
}

struct Load {
  ComPtr<ID3D11Device5> device;
  ComPtr<ID3D11DeviceContext4> context;
  ComPtr<ID3D11ComputeShader> shader;
  ComPtr<ID3D11UnorderedAccessView> view;
  ComPtr<ID3D11Fence> fence;
  HANDLE done = nullptr;
  std::uint64_t value = 0;
};

bool make_shader(ID3D11Device& device, std::uint32_t weight, ComPtr<ID3D11ComputeShader>& out) {
  const std::string rounds = std::to_string(weight);
  const std::array<D3D_SHADER_MACRO, 2> macros{
      D3D_SHADER_MACRO{.Name = "WEIGHT", .Definition = rounds.c_str()},
      D3D_SHADER_MACRO{.Name = nullptr, .Definition = nullptr}};
  ComPtr<ID3DBlob> code;
  ComPtr<ID3DBlob> errors;
  if (D3DCompile(kShader, std::string_view(kShader).size(), "gpu_load", macros.data(), nullptr, "main",
                 "cs_5_0", 0, 0, code.GetAddressOf(), errors.GetAddressOf()) < 0) {
    if (errors != nullptr) {
      std::cout << std::string_view(static_cast<const char*>(errors->GetBufferPointer()),
                                    errors->GetBufferSize())
                << '\n';
    }
    return false;
  }
  return device.CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                    out.GetAddressOf()) >= 0;
}

bool make_load(IDXGIAdapter1& adapter, std::uint32_t weight, Load& load) {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  if (D3D11CreateDevice(&adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                        device.GetAddressOf(), nullptr, context.GetAddressOf()) < 0 ||
      device.As(&load.device) < 0 || context.As(&load.context) < 0 ||
      !make_shader(*device.Get(), weight, load.shader)) {
    return false;
  }
  D3D11_TEXTURE2D_DESC description{};
  description.Width = kWidth;
  description.Height = kHeight;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
  ComPtr<ID3D11Texture2D> picture;
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): untyped out pointers
  if (device->CreateTexture2D(&description, nullptr, picture.GetAddressOf()) < 0 ||
      device->CreateUnorderedAccessView(picture.Get(), nullptr, load.view.GetAddressOf()) < 0 ||
      load.device->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_ID3D11Fence,
                               reinterpret_cast<void**>(load.fence.GetAddressOf())) < 0) {
    return false;
  }
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  load.done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  return load.done != nullptr;
}

// One batch: the shader over the whole picture, then waited for on the card's fence.
void one_batch(Load& load) {
  // NOLINTNEXTLINE(misc-const-correctness): the call takes the view itself, not a const one
  ID3D11UnorderedAccessView* const views = load.view.Get();
  load.context->CSSetShader(load.shader.Get(), nullptr, 0);
  load.context->CSSetUnorderedAccessViews(0, 1, &views, nullptr);
  load.context->Dispatch(kWidth / kGroup, kHeight / kGroup, 1);
  load.context->Signal(load.fence.Get(), ++load.value);
  load.context->Flush();
  if (load.fence->SetEventOnCompletion(load.value, load.done) >= 0) {
    WaitForSingleObject(load.done, INFINITE);
  }
}

int run(std::span<char* const> arguments) {
  constexpr int kHex = 16;
  constexpr int kDecimal = 10;
  constexpr std::uint32_t kIntel = 0x8086;
  constexpr std::uint32_t kWeight = 200;
  constexpr std::uint32_t kSeconds = 30;
  constexpr std::uint32_t kDuty = 50;
  constexpr std::uint32_t kPercent = 100;
  constexpr std::size_t kVendorDigits = 4;  // "VEN_" before them
  const auto text = [&](std::size_t at) {
    return arguments.size() > at ? std::string(arguments[at]) : std::string();
  };
  const auto number = [&](std::size_t at, std::uint32_t otherwise) {
    return arguments.size() > at ? static_cast<std::uint32_t>(std::strtoul(arguments[at], nullptr, kDecimal))
                                 : otherwise;
  };
  const std::string vendor_text = text(1);
  const std::uint32_t vendor =
      vendor_text.size() > kVendorDigits
          ? static_cast<std::uint32_t>(std::strtoul(vendor_text.substr(kVendorDigits).c_str(), nullptr, kHex))
          : kIntel;
  const std::uint32_t weight = number(2, kWeight);
  const std::uint32_t seconds = number(3, kSeconds);
  const std::uint32_t duty = std::min(number(4, kDuty), kPercent);
  const ComPtr<IDXGIAdapter1> adapter = adapter_of(vendor);
  Load load;
  if (adapter == nullptr || !make_load(*adapter.Get(), weight, load)) {
    std::cout << "no card or no load on it\n";
    return 1;
  }
  HANDLE timer =
      CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  const auto busy_for = kPeriod * duty / kPercent;
  const Clock::time_point end = Clock::now() + std::chrono::seconds(seconds);
  std::uint64_t batches = 0;
  Clock::duration on_card{};
  while (Clock::now() < end) {
    const Clock::time_point period = Clock::now();
    while (Clock::now() - period < busy_for) {
      const Clock::time_point batch = Clock::now();
      one_batch(load);
      on_card += Clock::now() - batch;
      ++batches;
    }
    const auto rest = kPeriod - (Clock::now() - period);
    if (rest > Clock::duration::zero() && timer != nullptr) {
      constexpr long long kHundredsOfNanoseconds = 100;
      LARGE_INTEGER due{};
      due.QuadPart =
          -std::chrono::duration_cast<std::chrono::nanoseconds>(rest).count() / kHundredsOfNanoseconds;
      SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
      WaitForSingleObject(timer, INFINITE);
    }
  }
  const double each_ms = batches == 0 ? 0.0
                                      : std::chrono::duration<double, std::milli>(on_card).count() /
                                            static_cast<double>(batches);
  std::cout << "gpu_load: " << batches << " batches in " << seconds << " s, " << each_ms << " ms each, duty "
            << duty << " %\n";
  if (timer != nullptr) {
    CloseHandle(timer);
  }
  CloseHandle(load.done);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  try {
    return run(std::span<char* const>(argv, static_cast<std::size_t>(argc)));
  } catch (const std::exception& failure) {
    (void)std::fputs(failure.what(), stderr);
    (void)std::fputs("\n", stderr);
  } catch (...) {
    (void)std::fputs("failed\n", stderr);
  }
  return 1;
}
