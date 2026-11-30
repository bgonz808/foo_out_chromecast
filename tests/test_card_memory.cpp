// What a cast leaves behind on the graphics card: parts of the picture's way set up,
// used and let go of several times over, with what this process then holds on the card
// (Windows' "GPU Process Memory" counters), its handles and its private memory after
// each round. What grows from round to round is a leak, and the part it shows in says
// whose.
//
// Found with it (2026-11-30, Intel Iris Xe; docs/video-backlog.md): a texture shared by
// NT handle that another device opens after it has been written to is never freed - not
// when both textures, the handle and both devices have gone; with a keyed mutex or
// without. Opened before its first write, it is freed. The ring's readers open a slot
// when its first picture comes, so every ring leaves its three textures behind.
//
// It takes a minute, so it runs only when asked: FOC_CARD_MEMORY=1. The rounds known to
// leak are printed, not failed, until the ring's readers open it before it is written.
#include <Windows.h>

// After Windows.h: process memory figures, performance counters.
#include <Pdh.h>
#include <PdhMsg.h>
#include <Psapi.h>
#include <d3d11_1.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/video/encode/nv12.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/gpu/gpu_nv12.h"
#include "core/video/gpu/shared_pictures.h"
#include "testing.h"

namespace {

using foc::video::EncodedFrame;
using foc::video::GpuNv12;
using foc::video::SharedPicture;
using foc::video::SharedPictureRing;
using foc::video::VideoEncoder;
using Microsoft::WRL::ComPtr;

constexpr std::uint32_t kWidth = 1920;
constexpr std::uint32_t kHeight = 1080;
constexpr int kPictures = 20;
constexpr int kRounds = 5;
constexpr int kWarmUp = 2;  // rounds whose growth is the first use's, not a leak
constexpr double kMegabyte = 1024.0 * 1024.0;

struct Held {
  double card_mb = 0.0;
  double private_mb = 0.0;
  DWORD handles = 0;
};

ComPtr<IDXGIAdapter3> adapter_of(std::uint64_t card) {
  ComPtr<IDXGIFactory1> factory;
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  void** const made = reinterpret_cast<void**>(factory.GetAddressOf());
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (CreateDXGIFactory1(IID_IDXGIFactory1, made) < 0) {
    return nullptr;
  }
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT index = 0; factory->EnumAdapters1(index, adapter.ReleaseAndGetAddressOf()) >= 0; ++index) {
    DXGI_ADAPTER_DESC1 description{};
    ComPtr<IDXGIAdapter3> newer;
    if (adapter->GetDesc1(&description) >= 0 && foc::video::card_id(description.AdapterLuid) == card &&
        adapter.As(&newer) >= 0) {
      return newer;
    }
  }
  return nullptr;
}

// This process's memory on every card, as Task Manager counts it (dedicated and shared).
// (DXGI's QueryVideoMemoryInfo reads 0 on Intel's integrated cards.)
double card_megabytes() {
  double bytes = 0.0;
  for (const wchar_t* kind : {L"Dedicated Usage", L"Shared Usage"}) {
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER counter = nullptr;
    const std::wstring path = std::format(L"\\GPU Process Memory(pid_{}_*)\\{}", GetCurrentProcessId(), kind);
    if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) {
      continue;
    }
    DWORD size = 0;
    DWORD count = 0;
    if (PdhAddEnglishCounterW(query, path.c_str(), 0, &counter) == ERROR_SUCCESS &&
        PdhCollectQueryData(query) == ERROR_SUCCESS &&
        PdhGetFormattedCounterArrayW(counter, PDH_FMT_LARGE, &size, &count, nullptr) ==
            static_cast<PDH_STATUS>(PDH_MORE_DATA)) {
      std::vector<std::byte> room(size);
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): PDH's array in bytes of its own sizing
      auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(room.data());
      if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_LARGE, &size, &count, items) == ERROR_SUCCESS) {
        // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-type-union-access):
        // PDH's array
        for (DWORD index = 0; index < count; ++index) {
          bytes += static_cast<double>(items[index].FmtValue.largeValue);
        }
        // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-type-union-access)
      }
    }
    PdhCloseQuery(query);
  }
  return bytes / kMegabyte;
}

Held held_now() {
  constexpr DWORD kSettle = 1500;  // the counters follow what was let go of about a second late
  Sleep(kSettle);
  Held held;
  held.card_mb = card_megabytes();
  PROCESS_MEMORY_COUNTERS_EX memory{};
  memory.cb = sizeof(memory);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the extended form of the same structure
  if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
                           sizeof(memory)) != 0) {
    held.private_mb = static_cast<double>(memory.PrivateUsage) / kMegabyte;
  }
  GetProcessHandleCount(GetCurrentProcess(), &held.handles);
  return held;
}

VideoEncoder::Setup setup(bool on_card) {
  VideoEncoder::Setup wanted;
  wanted.width = kWidth;
  wanted.height = kHeight;
  wanted.frames_per_second = 60;
  wanted.settings.kbps = 8000;
  wanted.settings.effort = 0;
  wanted.settings.keyframe_seconds = 2;
  wanted.settings.low_latency = true;
  wanted.on_gpu = on_card;
  return wanted;
}

ComPtr<ID3D11Device> device_on(IDXGIAdapter3& adapter, UINT flags) {
  ComPtr<ID3D11Device> device;
  if (D3D11CreateDevice(&adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION,
                        device.GetAddressOf(), nullptr, nullptr) < 0) {
    return nullptr;
  }
  return device;
}

ComPtr<ID3D11Texture2D> picture_on(ID3D11Device& device) {
  D3D11_TEXTURE2D_DESC description{};
  description.Width = kWidth;
  description.Height = kHeight;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_RENDER_TARGET;
  ComPtr<ID3D11Texture2D> picture;
  (void)device.CreateTexture2D(&description, nullptr, picture.GetAddressOf());
  return picture;
}

// By hand, the least that shows it: three textures made on one device, shared by NT
// handle, a picture copied into each in turn, each opened on a second device.
struct ByHand {
  bool keyed = true;        // shared with a keyed mutex (as the ring's are)
  bool opened_late = true;  // opened after its first picture was copied in (as the ring's readers do)
};
ByHand g_by_hand;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): chosen per run of rounds

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one experiment, read top to bottom
void by_hand_round(IDXGIAdapter3& adapter) {
  const ByHand how = g_by_hand;
  const ComPtr<ID3D11Device> drawing = device_on(adapter, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
  const ComPtr<ID3D11Device> reading = device_on(adapter, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
  ComPtr<ID3D11Device1> opener;
  if (drawing == nullptr || reading == nullptr || reading.As(&opener) < 0) {
    return;
  }
  ComPtr<ID3D11DeviceContext> context;
  drawing->GetImmediateContext(context.GetAddressOf());
  const ComPtr<ID3D11Texture2D> source = picture_on(*drawing.Get());
  D3D11_TEXTURE2D_DESC shared{};
  source->GetDesc(&shared);
  shared.BindFlags =
      static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE) | static_cast<UINT>(D3D11_BIND_RENDER_TARGET);
  shared.MiscFlags =
      static_cast<UINT>(D3D11_RESOURCE_MISC_SHARED_NTHANDLE) |
      static_cast<UINT>(how.keyed ? D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX : D3D11_RESOURCE_MISC_SHARED);
  constexpr std::size_t kSlots = 3;
  std::array<HANDLE, kSlots> handles{};
  std::array<ComPtr<ID3D11Texture2D>, kSlots> made;
  std::array<ComPtr<ID3D11Texture2D>, kSlots> opened;
  const auto open = [&](std::size_t slot) {
    if (opened.at(slot) == nullptr) {
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
      void** const out = reinterpret_cast<void**>(opened.at(slot).GetAddressOf());
      (void)opener->OpenSharedResource1(handles.at(slot), IID_ID3D11Texture2D, out);
    }
  };
  for (std::size_t slot = 0; slot < kSlots; ++slot) {
    ComPtr<IDXGIResource1> resource;
    if (drawing->CreateTexture2D(&shared, nullptr, made.at(slot).GetAddressOf()) < 0 ||
        made.at(slot).As(&resource) < 0 ||
        resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr,
                                     &handles.at(slot)) < 0) {
      std::cout << " [could not share]";
      return;
    }
    if (!how.opened_late) {
      open(slot);
    }
  }
  for (int number = 0; number < kPictures; ++number) {
    const std::size_t slot = static_cast<std::size_t>(number) % kSlots;
    ComPtr<IDXGIKeyedMutex> writer;
    ComPtr<IDXGIKeyedMutex> reader;
    const bool locked = how.keyed && made.at(slot).As(&writer) >= 0 &&
                        (writer->AcquireSync(0, 0) == S_OK || writer->AcquireSync(1, 0) == S_OK);
    if (locked || !how.keyed) {
      context->CopyResource(made.at(slot).Get(), source.Get());
    }
    if (locked) {
      writer->ReleaseSync(1);
    }
    open(slot);
    if (how.keyed && opened.at(slot) != nullptr && opened.at(slot).As(&reader) >= 0 &&
        reader->AcquireSync(1, 4) == S_OK) {
      reader->ReleaseSync(0);
    }
  }
  for (HANDLE handle : handles) {
    CloseHandle(handle);
  }
}

// A drawing device's pictures put into the ring: nobody reads them.
void ring_round(IDXGIAdapter3& adapter) {
  const ComPtr<ID3D11Device> drawing = device_on(adapter, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
  if (drawing == nullptr) {
    return;
  }
  const ComPtr<ID3D11Texture2D> source = picture_on(*drawing.Get());
  SharedPictureRing ring;
  for (int number = 0; number < kPictures && source != nullptr; ++number) {
    (void)ring.put(*source.Get());
  }
}

// The encoder alone, given pictures from memory.
void encoder_round(IDXGIAdapter3& /*adapter*/) {
  VideoEncoder encoder;
  if (!encoder.start(setup(false))) {
    return;
  }
  const std::vector<std::byte> picture(foc::video::nv12_bytes(kWidth, kHeight), std::byte{0x80});
  std::vector<EncodedFrame> out;
  for (int number = 0; number < kPictures; ++number) {
    (void)encoder.encode(picture, number == 0, out);
  }
  encoder.finish(out);
}

// All of it, as a cast with a Direct3D visualizer: drawn, shared, converted, encoded.
void whole_round(IDXGIAdapter3& adapter) {
  VideoEncoder encoder;
  if (!encoder.start(setup(true)) || encoder.device() == nullptr) {
    return;
  }
  const ComPtr<ID3D11Device> drawing = device_on(adapter, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
  if (drawing == nullptr) {
    return;
  }
  const ComPtr<ID3D11Texture2D> source = picture_on(*drawing.Get());
  SharedPictureRing ring;
  GpuNv12 converter(*encoder.device(), kWidth, kHeight);
  std::vector<EncodedFrame> out;
  for (int number = 0; number < kPictures && source != nullptr; ++number) {
    const std::optional<SharedPicture> shared = ring.put(*source.Get());
    ID3D11Texture2D* nv12 = shared ? converter.convert(*shared) : nullptr;
    if (nv12 != nullptr) {
      (void)encoder.encode(*nv12, number == 0, out);
    }
  }
  encoder.finish(out);
}

// Rounds of one part; what each left, printed, and what a round leaves once warm.
Held rounds(std::string_view name, IDXGIAdapter3& adapter, void (*round)(IDXGIAdapter3&)) {
  std::vector<Held> after;
  std::cout << "  " << name << ": card MB / private MB / handles after each round:";
  for (int number = 0; number < kRounds; ++number) {
    round(adapter);
    after.push_back(held_now());
    std::cout << "  " << static_cast<int>(after.back().card_mb) << '/'
              << static_cast<int>(after.back().private_mb) << '/' << after.back().handles;
  }
  const Held& first = after.at(kWarmUp);
  const Held& last = after.back();
  constexpr DWORD kSteps = kRounds - 1 - kWarmUp;
  const Held a_round{.card_mb = (last.card_mb - first.card_mb) / kSteps,
                     .private_mb = (last.private_mb - first.private_mb) / kSteps,
                     .handles = last.handles > first.handles ? (last.handles - first.handles) / kSteps : 0};
  std::cout << "\n    a round leaves: " << a_round.card_mb << " MB on the card, " << a_round.private_mb
            << " MB private, " << a_round.handles << " handles\n";
  return a_round;
}

FOC_TEST(what_a_cast_leaves_on_the_card) {
  if (GetEnvironmentVariableW(L"FOC_CARD_MEMORY", nullptr, 0) == 0) {
    std::cout << "  (run on request: FOC_CARD_MEMORY=1)\n";
    return;
  }
  std::uint64_t card = 0;
  {
    VideoEncoder probe;
    const bool started = probe.start(setup(true));
    const std::optional<std::uint64_t> found = probe.card();
    if (!started || probe.device() == nullptr || !found) {
      std::cout << "  (no hardware encoder on a graphics card here: skipped)\n";
      return;
    }
    card = *found;
  }
  const ComPtr<IDXGIAdapter3> adapter = adapter_of(card);
  FOC_CHECK(adapter != nullptr);
  if (adapter == nullptr) {
    return;
  }
  constexpr double kCardLimit = 1.0;  // MB a round
  // Clean, and to stay so:
  FOC_CHECK(rounds("the ring alone, never read", *adapter.Get(), ring_round).card_mb <= kCardLimit);
  g_by_hand = ByHand{.opened_late = false};
  FOC_CHECK(rounds("by hand: opened before the first copy", *adapter.Get(), by_hand_round).card_mb <=
            kCardLimit);
  // Known to leak (printed; see the head of this file):
  g_by_hand = ByHand{};
  (void)rounds("by hand: opened after the first copy (known: the textures stay)", *adapter.Get(),
               by_hand_round);
  g_by_hand = ByHand{.keyed = false};
  (void)rounds("by hand: the same without a keyed mutex (known: the same)", *adapter.Get(), by_hand_round);
  (void)rounds("the encoder alone (known: 3 handles a start)", *adapter.Get(), encoder_round);
  (void)rounds("drawn, shared, converted, encoded (known: the ring's textures stay)", *adapter.Get(),
               whole_round);
}

}  // namespace
