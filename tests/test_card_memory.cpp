// What a cast leaves behind on the graphics card: parts of the picture's way set up,
// used and let go of several times over, with what this process then holds on the card
// (Windows' "GPU Process Memory" counters), its handles and its private memory after
// each round. What grows from round to round is a leak, and the part it shows in says
// whose.
//
// Found with it (2026-11-30, Intel Iris Xe): a texture shared by
// NT handle that another device opens after it has been written to is never freed - not
// when both textures, the handle and both devices have gone; with a keyed mutex or
// without. Opened before its first write, it is freed. The ring's readers open a slot
// when its first picture comes, so every ring leaves its three textures behind.
//
// Two ways out leave nothing (the same day): the reader opens every slot before anything
// is written; or the reading device makes the textures and the drawing one opens them.
//
// It takes a minute, so it runs only when asked: FOC_CARD_MEMORY=1. The rounds known to
// leak are printed, not failed, until the ring's readers open it before it is written.
// FOC_SETUP_COSTS=1: what each stage of setting a cast's picture up and letting it go costs.
#include <Windows.h>

// After Windows.h: process memory figures, performance counters.
#include <Pdh.h>
#include <PdhMsg.h>
#include <Psapi.h>
#include <d3d11_1.h>
#include <dxgi1_4.h>
#include <mfapi.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/video/codec.h"
#include "core/video/encode/encoder_catalog.h"
#include "core/video/encode/nv12.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/gpu/gpu_nv12.h"
#include "core/video/gpu/shared_pictures.h"
#include "testing.h"

namespace {

using foc::video::EncodedFrame;
using foc::video::GpuNv12;
using foc::video::RingMaker;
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

ComPtr<ID3D11Texture2D> picture_on(ID3D11Device& device, std::uint32_t width = kWidth,
                                   std::uint32_t height = kHeight) {
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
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
  bool keyed = true;              // shared with a keyed mutex (as the ring's are)
  bool opened_late = true;        // opened after its first picture was copied in (as the ring's readers do)
  bool all_at_the_first = false;  // (opened late) every slot opened when the first picture comes
  bool made_by_reader = false;  // the reading device makes them; the drawing one opens each before it writes
};
ByHand g_by_hand;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): chosen per run of rounds

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one experiment, read top to bottom
void by_hand_round(IDXGIAdapter3& adapter) {
  const ByHand how = g_by_hand;
  const ComPtr<ID3D11Device> drawing = device_on(adapter, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
  const ComPtr<ID3D11Device> reading = device_on(adapter, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
  if (drawing == nullptr || reading == nullptr) {
    return;
  }
  const ComPtr<ID3D11Device>& maker = how.made_by_reader ? reading : drawing;
  ComPtr<ID3D11Device1> opener;
  if ((how.made_by_reader ? drawing : reading).As(&opener) < 0) {
    return;
  }
  ComPtr<ID3D11DeviceContext> context;
  drawing->GetImmediateContext(context.GetAddressOf());
  ComPtr<ID3D11DeviceContext> reading_context;
  reading->GetImmediateContext(reading_context.GetAddressOf());
  const ComPtr<ID3D11Texture2D> source = picture_on(*drawing.Get());
  const ComPtr<ID3D11Texture2D> read_into = picture_on(*reading.Get());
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
    if (maker->CreateTexture2D(&shared, nullptr, made.at(slot).GetAddressOf()) < 0 ||
        made.at(slot).As(&resource) < 0 ||
        resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr,
                                     &handles.at(slot)) < 0) {
      std::cout << " [could not share]";
      return;
    }
    if (!how.opened_late && !how.made_by_reader) {
      open(slot);
    }
  }
  // The drawing device's textures and the reading device's: which of the two opened them.
  std::array<ComPtr<ID3D11Texture2D>, kSlots>& drawn_into = how.made_by_reader ? opened : made;
  std::array<ComPtr<ID3D11Texture2D>, kSlots>& read_from = how.made_by_reader ? made : opened;
  int read = 0;
  for (int number = 0; number < kPictures; ++number) {
    const std::size_t slot = static_cast<std::size_t>(number) % kSlots;
    if (how.made_by_reader) {
      open(slot);  // (before its first picture, as it cannot be otherwise)
    }
    if (drawn_into.at(slot) == nullptr) {
      continue;
    }
    ComPtr<IDXGIKeyedMutex> writer;
    ComPtr<IDXGIKeyedMutex> reader;
    const bool locked = how.keyed && drawn_into.at(slot).As(&writer) >= 0 &&
                        (writer->AcquireSync(0, 0) == S_OK || writer->AcquireSync(1, 0) == S_OK);
    if (locked || !how.keyed) {
      context->CopyResource(drawn_into.at(slot).Get(), source.Get());
      context->Flush();
    }
    if (locked) {
      writer->ReleaseSync(1);
    }
    if (!how.made_by_reader) {
      for (std::size_t other = 0; other < kSlots; ++other) {
        if (other == slot || how.all_at_the_first) {
          open(other);
        }
      }
    }
    if (read_from.at(slot) == nullptr) {
      continue;
    }
    // The reader takes the picture: a copy of it on its own device.
    const bool taken = how.keyed && read_from.at(slot).As(&reader) >= 0 && reader->AcquireSync(1, 4) == S_OK;
    if (taken || !how.keyed) {
      reading_context->CopyResource(read_into.Get(), read_from.at(slot).Get());
      reading_context->Flush();
      ++read;
    }
    if (taken) {
      reader->ReleaseSync(0);
    }
  }
  if (read != kPictures) {
    std::cout << " [read " << read << " of " << kPictures << "]";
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

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): chosen per run of rounds
bool g_readers_ring = true;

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
  // As the pipeline does: the ring's textures are made on the encoder's device.
  std::optional<RingMaker> maker;
  if (g_readers_ring) {
    maker.emplace(*encoder.device());
  }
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

// Waits until the card has done what `context` was told (an event query), so a stage's
// time includes the card's part of it.
void until_done(ID3D11Device& device, ID3D11DeviceContext& context) {
  D3D11_QUERY_DESC description{};
  description.Query = D3D11_QUERY_EVENT;
  ComPtr<ID3D11Query> query;
  if (device.CreateQuery(&description, query.GetAddressOf()) < 0) {
    return;
  }
  context.End(query.Get());
  context.Flush();
  BOOL done = FALSE;
  constexpr int kTries = 2000;
  for (int tried = 0;
       tried < kTries && (context.GetData(query.Get(), &done, sizeof(done), 0) != S_OK || done == FALSE);
       ++tried) {
    Sleep(0);
  }
}

class Stages {
 public:
  void mark(std::string_view name) {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    LARGE_INTEGER a_second{};
    QueryPerformanceFrequency(&a_second);
    constexpr double kMs = 1000.0;
    const double ms =
        static_cast<double>(now.QuadPart - last_.QuadPart) * kMs / static_cast<double>(a_second.QuadPart);
    if (!name.empty()) {
      std::cout << std::format("  {} {:.1f}", name, ms);
    }
    QueryPerformanceCounter(&last_);
  }

 private:
  LARGE_INTEGER last_{};
};

// One cast's parts set up, used for a few pictures and let go of, each stage timed.
// NOLINTNEXTLINE(readability-function-cognitive-complexity,readability-function-size): one experiment, top to bottom
void timed_round(IDXGIAdapter3& adapter, bool keep_encoder, VideoEncoder* kept) {
  Stages stages;
  stages.mark({});
  ComPtr<ID3D11Device> drawing = device_on(adapter, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
  if (drawing == nullptr) {
    return;
  }
  ComPtr<ID3D11DeviceContext> context;
  drawing->GetImmediateContext(context.GetAddressOf());
  ComPtr<ID3D11Texture2D> source = picture_on(*drawing.Get());
  until_done(*drawing.Get(), *context.Get());
  stages.mark("device+picture");
  std::optional<VideoEncoder> own;
  VideoEncoder* encoder = kept;
  if (!keep_encoder) {
    own.emplace();
    encoder = &*own;
    if (!encoder->start(setup(true)) || encoder->device() == nullptr) {
      return;
    }
    stages.mark("encoder-start");
  }
  const RingMaker maker(*encoder->device());  // (as the pipeline: the ring is made on the encoder's device)
  auto ring = std::make_optional<SharedPictureRing>();
  if (!ring->ready(*drawing.Get(), kWidth, kHeight, DXGI_FORMAT_B8G8R8A8_UNORM)) {
    return;
  }
  until_done(*drawing.Get(), *context.Get());
  stages.mark("ring-made");
  auto converter = std::make_optional<GpuNv12>(*encoder->device(), kWidth, kHeight);
  stages.mark("converter");
  std::vector<EncodedFrame> out;
  constexpr int kTimed = 4;
  for (int number = 0; number < kPictures; ++number) {
    const std::optional<SharedPicture> shared = ring->put(*source.Get());
    until_done(*drawing.Get(), *context.Get());
    if (number < kTimed) {
      stages.mark(std::format("put{}", number));
    }
    ID3D11Texture2D* nv12 = shared ? converter->convert(*shared) : nullptr;
    if (number < kTimed) {
      stages.mark(std::format("convert{}", number));
    }
    if (nv12 != nullptr) {
      (void)encoder->encode(*nv12, number == 0, out);
    }
    if (number < kTimed) {
      stages.mark(std::format("encode{}", number));
    }
  }
  stages.mark("the-rest");
  if (!keep_encoder) {
    encoder->finish(out);  // (a finished encoder takes no more pictures: a kept one is not finished)
    stages.mark("| finish");
  }
  converter.reset();
  stages.mark("converter-gone");
  ring.reset();
  until_done(*drawing.Get(), *context.Get());
  stages.mark("ring-gone");
  if (!keep_encoder) {
    own.reset();
    stages.mark("encoder-gone");
  }
  source.Reset();
  context->ClearState();
  context->Flush();
  context.Reset();
  drawing.Reset();
  stages.mark("device-gone");
  std::cout << '\n';
}

// What each stage of setting a cast's picture up and letting it go costs (ms), cold and
// warm, and with the encoder kept from round to round: FOC_SETUP_COSTS=1.
FOC_TEST(what_setting_up_and_letting_go_costs) {
  if (GetEnvironmentVariableW(L"FOC_SETUP_COSTS", nullptr, 0) == 0) {
    std::cout << "  (run on request: FOC_SETUP_COSTS=1)\n";
    return;
  }
  std::cout << std::unitbuf;
  std::uint64_t card = 0;
  {
    Stages stages;
    stages.mark({});
    VideoEncoder probe;
    const bool started = probe.start(setup(true));
    stages.mark("  the very first encoder start (libraries loaded):");
    std::cout << '\n';
    const std::optional<std::uint64_t> found = probe.card();
    if (!started || probe.device() == nullptr || !found) {
      std::cout << "  (no hardware encoder on a graphics card here: skipped)\n";
      return;
    }
    card = *found;
  }
  const ComPtr<IDXGIAdapter3> adapter = adapter_of(card);
  if (adapter == nullptr) {
    return;
  }
  constexpr int kTimedRounds = 4;
  std::cout << "  everything made and let go of each round (ms):\n";
  for (int number = 0; number < kTimedRounds; ++number) {
    timed_round(*adapter.Get(), false, nullptr);
  }
  std::cout << "  the encoder kept; the ring, converter and drawing device new each round (ms):\n";
  VideoEncoder kept;
  if (!kept.start(setup(true))) {
    return;
  }
  for (int number = 0; number < kTimedRounds; ++number) {
    timed_round(*adapter.Get(), true, &kept);
  }
}

// What an encoder that is started and given nothing holds (a "primed" one, kept for the
// next cast): memory, the card's memory, handles - and, for whoever watches this process
// meanwhile (foc_perf.py threads <pid>), whether it wakes at all. FOC_IDLE_ENCODER=<seconds>.
FOC_TEST(what_an_idle_encoder_holds) {
  std::array<wchar_t, 16> text{};
  if (GetEnvironmentVariableW(L"FOC_IDLE_ENCODER", text.data(), static_cast<DWORD>(text.size())) == 0) {
    std::cout << "  (run on request: FOC_IDLE_ENCODER=<seconds>)\n";
    return;
  }
  const auto seconds = static_cast<DWORD>(_wtoi(text.data()));
  std::cout << std::unitbuf << "  pid " << GetCurrentProcessId() << '\n';
  const Held before = held_now();
  {
    VideoEncoder encoder;
    if (!encoder.start(setup(true))) {
      std::cout << "  (no encoder started)\n";
      return;
    }
    const Held started = held_now();
    std::cout << std::format(
        "  started and idle: {:+.1f} MB private, {:+.0f} MB on the card, {:+} handles\n",
        started.private_mb - before.private_mb, started.card_mb - before.card_mb,
        static_cast<long long>(started.handles) - static_cast<long long>(before.handles));
    constexpr DWORD kMsPerSecond = 1000;
    Sleep(seconds * kMsPerSecond);
    const Held later = held_now();
    std::cout << std::format("  after {} s idle: {:+.1f} MB private, {:+.0f} MB on the card, {:+} handles\n",
                             seconds, later.private_mb - before.private_mb, later.card_mb - before.card_mb,
                             static_cast<long long>(later.handles) - static_cast<long long>(before.handles));
  }
  const Held gone = held_now();
  std::cout << std::format("  let go: {:+.1f} MB private, {:+.0f} MB on the card, {:+} handles\n",
                           gone.private_mb - before.private_mb, gone.card_mb - before.card_mb,
                           static_cast<long long>(gone.handles) - static_cast<long long>(before.handles));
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
  g_by_hand = ByHand{.made_by_reader = true};
  FOC_CHECK(rounds("by hand: made by the reader, opened by the drawing device before it writes",
                   *adapter.Get(), by_hand_round)
                .card_mb <= kCardLimit);
  // Not a way out in the player (tried, 2026-11-30: no change): there all three slots have
  // been written before the reader first opens one. Here, where they have not, one stays:
  g_by_hand = ByHand{.all_at_the_first = true};
  (void)rounds("by hand: opened late, every slot at the first picture", *adapter.Get(), by_hand_round);
  // Known to leak (printed; see the head of this file):
  g_by_hand = ByHand{};
  (void)rounds("by hand: opened after the first copy (known: the textures stay)", *adapter.Get(),
               by_hand_round);
  g_by_hand = ByHand{.keyed = false};
  (void)rounds("by hand: the same without a keyed mutex (known: the same)", *adapter.Get(), by_hand_round);
  (void)rounds("the encoder alone (known: 3 handles a start)", *adapter.Get(), encoder_round);
  // The same with Media Foundation kept started over the rounds (each encoder starts and
  // shuts it down for itself otherwise): whose the 3 handles are.
  if (MFStartup(MF_VERSION) >= 0) {
    (void)rounds("the encoder alone, Media Foundation kept started", *adapter.Get(), encoder_round);
    MFShutdown();
  }
  g_readers_ring = false;
  (void)rounds(
      "drawn, shared, converted, encoded - the ring made by the drawing device (known: its textures stay)",
      *adapter.Get(), whole_round);
  g_readers_ring = true;
  FOC_CHECK(rounds("drawn, shared, converted, encoded - the ring made by the reader (as the player does)",
                   *adapter.Get(), whole_round)
                .card_mb <= kCardLimit);
}

// What the hardware encoder holds by its settings at a cast's size, and what the other
// parts of the picture's way on the card hold beside it (the user, 2026-12-06: "What is the
// ~640MB? 640mb of ours?!?" - a trace of their cast's start: ~640 MB committed in Intel's
// driver). Private memory and memory on the card as Windows counts them, after each part
// is made, after two seconds of pictures, and after it is let go. Runs on request:
// FOC_ENCODER_HOLDS=WxH (3840x2160: the user's 2160p).
struct HoldsCase {
  foc::video::Codec codec = foc::video::Codec::Hevc;
  std::uint32_t references = 0;  // 0: the encoder's choice
  std::uint32_t effort = 0;      // 0 Faster, 50 Balanced, 100 Better (settings::effort_of)
};

constexpr std::string_view speed_name(std::uint32_t effort) noexcept {
  constexpr std::uint32_t kBalanced = 50;
  if (effort == 0) {
    return "Faster";
  }
  return effort <= kBalanced ? "Balanced" : "Better";
}

// As the user's cast (config, 2026-12-06): quality 80, keyframe every 8 s, 60 a second.
VideoEncoder::Setup holds_setup(std::uint32_t width, std::uint32_t height, const HoldsCase& which) {
  constexpr std::uint32_t kRate = 60;
  constexpr std::uint32_t kQuality = 80;
  constexpr std::uint32_t kKbps = 25000;
  constexpr std::uint32_t kKeyframeSeconds = 8;
  VideoEncoder::Setup wanted;
  wanted.width = width;
  wanted.height = height;
  wanted.frames_per_second = kRate;
  wanted.settings.rate_control = foc::video::RateControl::Quality;
  wanted.settings.quality = kQuality;
  wanted.settings.kbps = kKbps;
  wanted.settings.effort = which.effort;
  wanted.settings.references = which.references;
  wanted.settings.keyframe_seconds = kKeyframeSeconds;
  wanted.settings.low_latency = true;
  wanted.codec = which.codec;
  wanted.on_gpu = true;
  wanted.prefer_vendor = "VEN_8086";  // Intel's: a test never wakes the discrete card
  return wanted;
}

// Pictures that change, drawn on the encoder's own device, converted and encoded as a
// cast's are (the encoder is not finished: what it holds while it runs is measured).
class Feed {
 public:
  Feed(ID3D11Device& device, std::uint32_t width, std::uint32_t height) : converter_(device, width, height) {
    device.GetImmediateContext(context_.GetAddressOf());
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
    if (device.CreateTexture2D(&description, nullptr, source_.GetAddressOf()) >= 0) {
      (void)device.CreateRenderTargetView(source_.Get(), nullptr, view_.GetAddressOf());
    }
  }

  // The frames made (0: the way failed somewhere).
  std::size_t encode(VideoEncoder& encoder, int pictures) {
    constexpr int kCycle = 60;
    std::size_t frames = 0;
    for (int number = 0; number < pictures && view_ != nullptr; ++number) {
      const float shade = static_cast<float>(number % kCycle) / static_cast<float>(kCycle);
      const std::array<float, 4> color{shade, 1.0F - shade, 0.5F, 1.0F};
      context_->ClearRenderTargetView(view_.Get(), color.data());
      ID3D11Texture2D* nv12 = converter_.convert(*source_.Get());
      if (nv12 == nullptr || !encoder.encode(*nv12, number == 0, out_)) {
        return 0;
      }
      frames += out_.size();
      out_.clear();
    }
    return frames;
  }

 private:
  ComPtr<ID3D11DeviceContext> context_;
  ComPtr<ID3D11Texture2D> source_;
  ComPtr<ID3D11RenderTargetView> view_;
  GpuNv12 converter_;
  std::vector<EncodedFrame> out_;
};

std::string held_change(const Held& from, const Held& to) {
  return std::format("{:+6.0f} MB private {:+6.0f} MB card", to.private_mb - from.private_mb,
                     to.card_mb - from.card_mb);
}

// The references the encoder says it uses ("?" if it will not say).
std::string references_now(const VideoEncoder& encoder) {
  for (const foc::video::SettingNote& note : encoder.settings_taken()) {
    if (note.name == "reference frames") {
      return note.now ? std::to_string(*note.now) : std::string("?");
    }
  }
  return "-";
}

// The parts of the picture's way, made one after another as the player makes them, each
// one's growth printed; then all let go.
void parts_held(std::uint32_t width, std::uint32_t height, const HoldsCase& which, int pictures) {
  const Held before = held_now();
  VideoEncoder encoder;
  if (!encoder.start(holds_setup(width, height, which)) || encoder.device() == nullptr) {
    std::cout << "  (the encoder did not start: " << encoder.problem() << ")\n";
    return;
  }
  const Held started = held_now();
  std::cout << "  encoder started:               " << held_change(before, started) << '\n';
  const std::optional<std::uint64_t> card = encoder.card();
  const ComPtr<IDXGIAdapter3> adapter = card ? adapter_of(*card) : nullptr;
  const ComPtr<ID3D11Device> drawing =
      adapter != nullptr ? device_on(*adapter.Get(), D3D11_CREATE_DEVICE_BGRA_SUPPORT) : nullptr;
  if (drawing == nullptr) {
    return;
  }
  ComPtr<ID3D11DeviceContext> context;
  drawing->GetImmediateContext(context.GetAddressOf());
  const ComPtr<ID3D11Texture2D> source = picture_on(*drawing.Get(), width, height);
  until_done(*drawing.Get(), *context.Get());
  const Held drawn = held_now();
  std::cout << "  a drawing device and its picture (a visualizer's own): " << held_change(started, drawn)
            << '\n';
  std::optional<RingMaker> maker(std::in_place, *encoder.device());
  std::optional<SharedPictureRing> ring(std::in_place);
  if (!ring->ready(*drawing.Get(), width, height, DXGI_FORMAT_B8G8R8A8_UNORM)) {
    return;
  }
  until_done(*drawing.Get(), *context.Get());
  const Held ringed = held_now();
  std::cout << "  the shared ring:               " << held_change(drawn, ringed) << '\n';
  std::optional<GpuNv12> converter(std::in_place, *encoder.device(), width, height);
  std::vector<EncodedFrame> out;
  std::size_t frames = 0;
  for (int number = 0; number < pictures && source != nullptr; ++number) {
    const std::optional<SharedPicture> shared = ring->put(*source.Get());
    ID3D11Texture2D* nv12 = shared ? converter->convert(*shared) : nullptr;
    if (nv12 != nullptr && encoder.encode(*nv12, number == 0, out)) {
      frames += out.size();
      out.clear();
    }
  }
  const Held busy = held_now();
  std::cout << "  converter and " << pictures << " pictures (" << frames
            << " frames): " << held_change(ringed, busy) << '\n';
  std::cout << "  all of it:                     " << held_change(before, busy) << '\n';
  encoder.finish(out);
  converter.reset();
  ring.reset();
  maker.reset();
}

FOC_TEST(what_the_encoder_holds_by_setting) {
  std::array<wchar_t, 32> text{};
  if (GetEnvironmentVariableW(L"FOC_ENCODER_HOLDS", text.data(), static_cast<DWORD>(text.size())) == 0) {
    std::cout << "  (run on request: FOC_ENCODER_HOLDS=WxH)\n";
    return;
  }
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  {
    const std::wstring_view size(text.data());
    const std::size_t by = size.find(L'x');
    if (by != std::wstring_view::npos) {
      width = static_cast<std::uint32_t>(std::wcstoul(std::wstring(size.substr(0, by)).c_str(), nullptr, 10));
      height =
          static_cast<std::uint32_t>(std::wcstoul(std::wstring(size.substr(by + 1)).c_str(), nullptr, 10));
    }
  }
  if (width == 0 || height == 0) {
    std::cout << "  (FOC_ENCODER_HOLDS: WxH, e.g. 3840x2160)\n";
    return;
  }
  std::cout << std::unitbuf;
  constexpr int kTwoSeconds = 120;  // two seconds at 60
  constexpr std::uint32_t kBetter = 100;
  constexpr std::uint32_t kBalanced = 50;
  const HoldsCase users{.codec = foc::video::Codec::Hevc, .references = 4, .effort = kBetter};
  {
    const Held cold = held_now();
    VideoEncoder first;
    if (!first.start(holds_setup(width, height, users)) || first.device() == nullptr) {
      std::cout << "  (no hardware encoder on a graphics card here: skipped)\n";
      return;
    }
    const Held warm = held_now();
    std::cout << "  " << first.name() << ", " << width << 'x' << height
              << "\n  the very first start: " << held_change(cold, warm) << " (libraries loaded)\n";
  }
  std::cout << "  the parts of the way, as the user's cast (HEVC, references 4, Better):\n";
  parts_held(width, height, users, kTwoSeconds);
  using foc::video::Codec;
  const std::array cases{
      HoldsCase{.codec = Codec::Hevc, .references = 4, .effort = kBetter},
      HoldsCase{.codec = Codec::Hevc, .references = 4, .effort = kBalanced},
      HoldsCase{.codec = Codec::Hevc, .references = 4, .effort = 0},
      HoldsCase{.codec = Codec::Hevc, .references = 2, .effort = kBetter},
      HoldsCase{.codec = Codec::Hevc, .references = 1, .effort = kBetter},
      HoldsCase{.codec = Codec::Hevc, .references = 1, .effort = 0},
      HoldsCase{.codec = Codec::Hevc, .references = 0, .effort = kBetter},
      HoldsCase{.codec = Codec::H264, .references = 4, .effort = kBetter},
      HoldsCase{.codec = Codec::H264, .references = 1, .effort = 0},
  };
  std::cout << "  each setting (the encoder alone: started / after " << kTwoSeconds
            << " pictures, its feed let go / left after it was let go):\n";
  constexpr int kPasses = 2;  // how far two runs of one setting differ: the noise
  for (int pass = 1; pass <= kPasses; ++pass) {
    for (const HoldsCase& which : cases) {
      const Held before = held_now();
      std::optional<VideoEncoder> encoder(std::in_place);
      if (!encoder->start(holds_setup(width, height, which)) || encoder->device() == nullptr) {
        std::cout << "  (did not start: " << encoder->problem() << ")\n";
        continue;
      }
      const Held started = held_now();
      std::optional<Feed> feed(std::in_place, *encoder->device(), width, height);
      const std::size_t frames = feed->encode(*encoder, kTwoSeconds);
      feed.reset();
      const Held encoding = held_now();
      std::vector<EncodedFrame> out;
      encoder->finish(out);
      const std::string references = references_now(*encoder);
      encoder.reset();
      const Held gone = held_now();
      std::cout << std::format("  {} {} refs {} ({}) {:8}: {} / {} / {}  [{} frames]\n", pass,
                               foc::video::codec_name(which.codec), which.references, references,
                               speed_name(which.effort), held_change(before, started),
                               held_change(before, encoding), held_change(before, gone), frames);
    }
  }
}

}  // namespace
