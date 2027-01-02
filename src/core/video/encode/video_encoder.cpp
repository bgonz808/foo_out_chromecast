#include "video_encoder.h"

#include "core/attributes.h"
#include "core/net.h"
#include "core/sync.h"
#include "core/timing/let_go_timer.h"
#include "core/video/encode/nv12.h"
#include "core/video/gpu/shared_pictures.h"
#include "level_limits.h"
#include "media_foundation.h"

#include <Windows.h>

#include <Mferror.h>
#include <codecapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <icodecapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <objbase.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace foc::video {
namespace {

using Microsoft::WRL::ComPtr;

constexpr LONGLONG kTicksPerSecond = 10'000'000;  // Media Foundation counts time in 100 ns
constexpr std::uint32_t kBitsPerKilobit = 1000;

// The profile asked of the encoder: HEVC Main or Main10, H.264 High.
constexpr std::uint32_t profile_of(bool hevc, bool ten) noexcept {
  constexpr std::uint32_t kHighProfile = 100;  // eAVEncH264VProfile_High
  if (!hevc) {
    return kHighProfile;
  }
  return static_cast<std::uint32_t>(ten ? eAVEncH265VProfile_Main_420_10 : eAVEncH265VProfile_Main_420_8);
}

// The encoder settings used, by their identifiers (CODECAPI_* in Windows' headers,
// which offer them only through a compiler extension).
constexpr GUID kAVEncCommonRateControlMode = {.Data1 = 0x1c0608e9,
                                              .Data2 = 0x370c,
                                              .Data3 = 0x4710,
                                              .Data4 = {0x8a, 0x58, 0xcb, 0x61, 0x81, 0xc4, 0x24, 0x23}};
constexpr GUID kAVEncCommonMeanBitRate = {.Data1 = 0xf7222374,
                                          .Data2 = 0x2144,
                                          .Data3 = 0x4815,
                                          .Data4 = {0xb5, 0x50, 0xa3, 0x7f, 0x8e, 0x12, 0xee, 0x52}};
constexpr GUID kAVEncCommonQuality = {.Data1 = 0xfcbf57a3,
                                      .Data2 = 0x7ea5,
                                      .Data3 = 0x4b0c,
                                      .Data4 = {0x96, 0x44, 0x69, 0xb4, 0x0c, 0x39, 0xc3, 0x91}};
constexpr GUID kAVEncCommonMaxBitRate = {.Data1 = 0x9651eae4,
                                         .Data2 = 0x39b9,
                                         .Data3 = 0x4ebf,
                                         .Data4 = {0x85, 0xef, 0xd7, 0xf4, 0x44, 0xec, 0x74, 0x65}};
constexpr GUID kAVEncCommonBufferSize = {.Data1 = 0x0db96574,
                                         .Data2 = 0xb6a4,
                                         .Data3 = 0x4c8b,
                                         .Data4 = {0x81, 0x06, 0x37, 0x73, 0xde, 0x03, 0x10, 0xcd}};
constexpr GUID kAVEncVideoMaxNumRefFrame = {.Data1 = 0x964829ed,
                                            .Data2 = 0x94f9,
                                            .Data3 = 0x43b4,
                                            .Data4 = {0xb7, 0x4d, 0xef, 0x40, 0x94, 0x4b, 0x69, 0xa0}};
constexpr GUID kAVEncMPVDefaultBPictureCount = {.Data1 = 0x8d390aac,
                                                .Data2 = 0xdc5c,
                                                .Data3 = 0x4200,
                                                .Data4 = {0xb5, 0x7f, 0x81, 0x4d, 0x04, 0xba, 0xba, 0xb2}};
constexpr GUID kAVEncMPVGOPSize = {.Data1 = 0x95f31b26,
                                   .Data2 = 0x95a4,
                                   .Data3 = 0x41aa,
                                   .Data4 = {0x93, 0x03, 0x24, 0x6a, 0x7f, 0xc6, 0xee, 0xf1}};
constexpr GUID kAVEncCommonQualityVsSpeed = {.Data1 = 0x98332df8,
                                             .Data2 = 0x03cd,
                                             .Data3 = 0x476b,
                                             .Data4 = {0x89, 0xfa, 0x3f, 0x9e, 0x44, 0x2d, 0xec, 0x9f}};
constexpr GUID kAVEncNumWorkerThreads = {.Data1 = 0xb0c8bf60,
                                         .Data2 = 0x16f7,
                                         .Data3 = 0x4951,
                                         .Data4 = {0xa3, 0x0b, 0x1d, 0xb1, 0x60, 0x92, 0x93, 0xd6}};
constexpr GUID kAVLowLatencyMode = {.Data1 = 0x9c27891a,
                                    .Data2 = 0xed7a,
                                    .Data3 = 0x40e1,
                                    .Data4 = {0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee}};
constexpr GUID kAVEncVideoEncodeQP = {.Data1 = 0x2cb5696b,
                                      .Data2 = 0x23fb,
                                      .Data3 = 0x4ce1,
                                      .Data4 = {0xa0, 0xf9, 0xef, 0x5b, 0x90, 0xfd, 0x55, 0xca}};
constexpr GUID kAVEncMPVSceneDetection = {.Data1 = 0x552799f1,
                                          .Data2 = 0xdb4c,
                                          .Data3 = 0x405b,
                                          .Data4 = {0x8a, 0x3a, 0xc9, 0x3f, 0x2d, 0x06, 0x74, 0xdc}};
constexpr GUID kAVEncVideoForceKeyFrame = {.Data1 = 0x398c1b98,
                                           .Data2 = 0x8353,
                                           .Data3 = 0x475a,
                                           .Data4 = {0x9e, 0xf2, 0x8f, 0x26, 0x5d, 0x26, 0x03, 0x45}};

// A string attribute of an encoder's entry.
std::string text_of(IMFActivate& candidate, const GUID& which) {
  wchar_t* text = nullptr;
  UINT32 length = 0;
  std::string result;
  if (candidate.GetAllocatedString(which, &text, &length) >= 0 && text != nullptr) {
    result = to_utf8(std::wstring_view(text, length));
  }
  CoTaskMemFree(text);
  return result;
}

std::string name_of(IMFActivate& candidate) {
  return text_of(candidate, MFT_FRIENDLY_NAME_Attribute);
}

using Activations = std::vector<ComPtr<IMFActivate>>;

// Keeps what an enumeration found (ours to release) and frees its array.
void keep_found(IMFActivate** found, UINT32 count, Activations& into) {
  if (found == nullptr) {
    return;
  }
  for (IMFActivate* one : std::span<IMFActivate*>(found, count)) {
    if (one != nullptr) {
      ComPtr<IMFActivate> held;
      held.Attach(one);
      into.push_back(std::move(held));
    }
  }
  CoTaskMemFree(static_cast<void*>(found));
}

// MFTEnum2 (Windows 10 1703 and later), looked up so that older Windows still loads us.
using EnumerateTwo = HRESULT(WINAPI*)(GUID, UINT32, const MFT_REGISTER_TYPE_INFO*,
                                      const MFT_REGISTER_TYPE_INFO*, IMFAttributes*, IMFActivate***, UINT32*);
EnumerateTwo enumerate_two() {
  const HMODULE platform = GetModuleHandleW(L"mfplat.dll");
  if (platform == nullptr) {
    return nullptr;
  }
  // GetProcAddress's untyped result, as copy_graphics.cpp does it.
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
  void* const found = reinterpret_cast<void*>(GetProcAddress(platform, "MFTEnum2"));
  return reinterpret_cast<EnumerateTwo>(found);
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
}

// The H.264 encoders of one kind, in Windows' order of preference. Hardware ones are
// found card by card, so that each says which card it runs on (MFT_ENUM_ADAPTER_LUID),
// as Chromium does; without MFTEnum2 they do not say.
// The hardware encoders that refused to be created (encoder_refused), by card and codec:
// a few, oldest replaced. Never destroyed: an encoder may start while the DLL's statics go.
struct Refusals {
  static constexpr std::size_t kKept = 8;
  struct Refusal {
    std::uint64_t card = 0;
    Codec codec = Codec::H264;
  };
  Mutex mutex;
  std::array<Refusal, kKept> kept FOC_GUARDED_BY(mutex){};
  std::size_t count FOC_GUARDED_BY(mutex) = 0;
};
Refusals& refusals() {
  static Refusals& kept = *new Refusals;  // NOLINT(cppcoreguidelines-owning-memory)
  return kept;
}

// The card an encoder found card by card says it runs on.
std::optional<std::uint64_t> card_of_encoder(IMFActivate& encoder) {
  LUID adapter_id{};
  UINT32 size = 0;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): a blob of bytes
  if (encoder.GetBlob(MFT_ENUM_ADAPTER_LUID, reinterpret_cast<UINT8*>(&adapter_id), sizeof(adapter_id),
                      &size) < 0 ||
      size != sizeof(adapter_id)) {
    return std::nullopt;
  }
  return card_id(adapter_id);
}

void remember_refusal(std::uint64_t card, Codec codec) {
  Refusals& memory = refusals();
  const MutexLock lock(memory.mutex);
  memory.kept.at(memory.count % Refusals::kKept) = Refusals::Refusal{.card = card, .codec = codec};
  ++memory.count;
}

// ---- An encoder's rest before its last release
//
// NVIDIA's encoder queues work on Media Foundation's threads that does not hold the encoder
// itself: released while such work is queued, the work runs into freed memory - it crashed
// foobar2000 after a cast's picture had ended (2026-12-05). tools/encoder_probe churn (start,
// eight pictures, stop, 100 times): 7 of 7 runs crashed, with the encoder shut down first by
// Media Foundation's rule still 3 of 3; with the shut-down encoders kept, 0 of 3. So a shut-down
// encoder is kept - with its activation and the graphics device it used - for a short rest,
// then let go on a pool thread: never at once, never for ever (at most kRestingMost at once:
// a full rest lets the oldest go early). Windows' software encoder does not rest: it needs no
// such care (330 let go at once, no crash), and each holds memory by the processor's threads -
// 320 MB at 720p with 20 of them, so 16 resting held 5.3 GB (2026-12-14).
void let_rested_go(bool all);

struct Resting {
  static constexpr std::size_t kRestingMost = 16;
  struct Kept {
    ComPtr<IUnknown> encoder;
    ComPtr<IUnknown> activation;
    ComPtr<IUnknown> manager;
    ComPtr<IUnknown> device;
    std::chrono::steady_clock::time_point since;
    // Media Foundation started for it (MFStartup counts): the encoder that let it go has
    // shut its own start down, and with nothing else keeping it, Media Foundation would be
    // gone before the encoder is let go (the tests' process died so, 2026-12-05).
    bool started = false;
    // In this order: the encoder before its activation - the activation's last release lets
    // Media Foundation unload the encoder's library, and the encoder's own release would
    // then call into code that is gone (Intel's: tools/encoder_probe churn, 2026-12-05) -
    // then Media Foundation's start.
    void let_go() noexcept {
      encoder.Reset();
      activation.Reset();
      manager.Reset();
      device.Reset();
      if (started) {
        MFShutdown();
        started = false;
      }
    }
  };
  Mutex mutex;
  std::array<Kept, kRestingMost> kept FOC_GUARDED_BY(mutex){};
  std::size_t next FOC_GUARDED_BY(mutex) = 0;
  std::chrono::milliseconds rest FOC_GUARDED_BY(mutex){kEncoderRest};
  LetGoTimer timer{[] { let_rested_go(false); }};
};

Resting& resting() {
  // Never destroyed: an encoder may be let go while the DLL's statics go.
  static Resting& kept = *new Resting;  // NOLINT(cppcoreguidelines-owning-memory)
  return kept;
}

// Those that have rested long enough (`all`: every one) are let go, outside the lock; the
// timer is armed again for the rest still resting.
void let_rested_go(bool all) {
  Resting& place = resting();
  std::array<Resting::Kept, Resting::kRestingMost> going{};
  std::optional<std::chrono::milliseconds> soonest;
  {
    const MutexLock lock(place.mutex);
    const auto now = std::chrono::steady_clock::now();
    for (std::size_t index = 0; index < place.kept.size(); ++index) {
      Resting::Kept& one = place.kept.at(index);
      if (one.encoder == nullptr && one.activation == nullptr) {
        continue;
      }
      const auto rested = std::chrono::duration_cast<std::chrono::milliseconds>(now - one.since);
      if (all || rested >= place.rest) {
        going.at(index) = std::move(one);
        one = Resting::Kept{};
      } else {
        soonest = std::min(soonest.value_or(place.rest), place.rest - rested);
      }
    }
    if (soonest) {
      place.timer.arm(*soonest);
    }
  }
  // (Here, no lock held; on a pool thread, in the multithreaded apartment the encoders were
  // made in.)
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  for (Resting::Kept& one : going) {
    one.let_go();
  }
  if (com >= 0) {
    CoUninitialize();
  }
}

// A shut-down encoder handed to its rest.
void rest(ComPtr<IUnknown> encoder, ComPtr<IUnknown> activation, ComPtr<IUnknown> manager,
          ComPtr<IUnknown> device) {
  Resting& place = resting();
  Resting::Kept early{};
  {
    const MutexLock lock(place.mutex);
    Resting::Kept& slot = place.kept.at(place.next % Resting::kRestingMost);
    early = std::move(slot);  // (a full rest: the oldest goes early - below, no lock held)
    slot = Resting::Kept{.encoder = std::move(encoder),
                         .activation = std::move(activation),
                         .manager = std::move(manager),
                         .device = std::move(device),
                         .since = std::chrono::steady_clock::now(),
                         .started = MFStartup(MF_VERSION) >= 0};
    ++place.next;
    place.timer.arm(place.rest);
  }
  early.let_go();
}

Activations encoders_found(Codec codec, bool hardware) {
  const MFT_REGISTER_TYPE_INFO output{
      .guidMajorType = MFMediaType_Video,
      .guidSubtype = codec == Codec::Hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264};
  const UINT32 flags =
      (hardware ? static_cast<UINT32>(MFT_ENUM_FLAG_HARDWARE) : static_cast<UINT32>(MFT_ENUM_FLAG_SYNCMFT)) |
      static_cast<UINT32>(MFT_ENUM_FLAG_SORTANDFILTER);
  Activations found;
  auto* const per_card = hardware ? enumerate_two() : nullptr;
  ComPtr<IDXGIFactory1> factory;
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  void** const factory_out = reinterpret_cast<void**>(factory.GetAddressOf());
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (per_card != nullptr && CreateDXGIFactory1(IID_IDXGIFactory1, factory_out) >= 0) {
    ComPtr<IDXGIAdapter1> card;
    for (UINT index = 0; factory->EnumAdapters1(index, card.ReleaseAndGetAddressOf()) >= 0; ++index) {
      DXGI_ADAPTER_DESC1 description{};
      ComPtr<IMFAttributes> filter;
      // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): a blob of bytes
      const auto* luid = reinterpret_cast<const UINT8*>(&description.AdapterLuid);
      // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
      if (card->GetDesc1(&description) < 0 || MFCreateAttributes(&filter, 1) < 0 ||
          filter->SetBlob(MFT_ENUM_ADAPTER_LUID, luid, sizeof(LUID)) < 0) {
        continue;
      }
      IMFActivate** list = nullptr;
      UINT32 count = 0;
      const std::size_t before = found.size();
      if (per_card(MFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, &output, filter.Get(), &list, &count) >= 0) {
        keep_found(list, count, found);
      }
      for (std::size_t added = before; added < found.size(); ++added) {
        (void)found.at(added)->SetBlob(MFT_ENUM_ADAPTER_LUID, luid, sizeof(LUID));  // so that it says
      }
    }
    if (!found.empty()) {
      return found;
    }
  }
  IMFActivate** list = nullptr;
  UINT32 count = 0;
  if (MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, &output, &list, &count) >= 0) {
    keep_found(list, count, found);
  }
  return found;
}

// A picture format: `subtype` at this size and rate.
ComPtr<IMFMediaType> picture_type(const GUID& subtype, const VideoEncoder::Setup& setup) {
  ComPtr<IMFMediaType> type;
  if (MFCreateMediaType(&type) < 0) {
    return nullptr;
  }
  type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  type->SetGUID(MF_MT_SUBTYPE, subtype);
  type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, setup.width, setup.height);
  MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, setup.frames_per_second, 1);
  MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  return type;
}

// One of the encoder's settings, as the whole number or the yes/no it takes. Windows
// passes these in a union that says which of its members is meant.
// NOLINTBEGIN(cppcoreguidelines-pro-type-union-access)
void set_number(ICodecAPI* api, const GUID& which, std::uint32_t value) {
  if (api == nullptr) {
    return;
  }
  VARIANT setting{};
  setting.vt = VT_UI4;
  setting.ulVal = value;
  (void)api->SetValue(&which, &setting);  // an encoder that does not know a setting keeps its own
}

// A setting's value as a whole number: yes/no as 1/0. None for a kind not used here.
std::optional<std::uint32_t> number_of(const VARIANT& value) {
  switch (value.vt) {
    case VT_UI4:
      return value.ulVal;
    case VT_BOOL:
      return value.boolVal != VARIANT_FALSE ? 1U : 0U;
    case VT_UI8:
      return static_cast<std::uint32_t>(value.ullVal);
    default:
      return std::nullopt;
  }
}

VARIANT number_value(std::uint32_t value) {
  VARIANT setting{};
  setting.vt = VT_UI4;
  setting.ulVal = value;
  return setting;
}

VARIANT flag_value(bool value) {
  VARIANT setting{};
  setting.vt = VT_BOOL;
  setting.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
  return setting;
}
// NOLINTEND(cppcoreguidelines-pro-type-union-access)

}  // namespace

// Textures pictures are uploaded into, used in turn: the encoder (low latency) is done
// with one long before it comes round again.
constexpr std::size_t kTextureRing = 8;

class VideoEncoder::Impl {
 public:
  Impl() = default;
  // An encoder made by ActivateObject lives until ShutdownObject: without close(), every
  // encoder (with its graphics device and surfaces) outlived its owner.
  ~Impl() { close(); }
  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;
  Impl(Impl&&) = delete;
  Impl& operator=(Impl&&) = delete;

  [[nodiscard]] bool start(const Setup& setup) {
    problem_.clear();
    passed_over_.clear();
    setup_ = setup;
    fed_ = 0;
    wanted_ = 0;
    if (!media_.ready()) {
      problem_ = "Windows' media components could not be started.";
      return false;
    }
    if (setup.width == 0 || setup.height == 0 || setup.frames_per_second == 0 || (setup.width % 2) != 0 ||
        (setup.height % 2) != 0) {
      problem_ = "The picture size or rate is not one an encoder takes.";
      return false;
    }
    // HEVC: hardware only (software HEVC is not offered: far slower, and unmeasured).
    if ((setup.allow_hardware && open(true)) ||
        ((setup.codec == Codec::H264 || setup.software_hevc) && open(false))) {
      return true;
    }
    if (problem_.empty()) {
      problem_ = "No H.264 encoder on this PC could be started.";
    }
    return false;
  }

  [[nodiscard]] const std::string& problem() const noexcept FOC_LIFETIMEBOUND { return problem_; }
  [[nodiscard]] const std::string& name() const noexcept FOC_LIFETIMEBOUND { return name_; }
  [[nodiscard]] bool hardware() const noexcept { return hardware_; }
  [[nodiscard]] bool gpu() const noexcept { return gpu_; }
  [[nodiscard]] const std::string& gpu_note() const noexcept FOC_LIFETIMEBOUND { return gpu_note_; }
  [[nodiscard]] std::optional<std::int32_t> priority_result() const noexcept { return priority_result_; }
  [[nodiscard]] std::span<const SettingNote> settings_taken() const noexcept FOC_LIFETIMEBOUND {
    return notes_;
  }
  [[nodiscard]] std::span<const std::string> passed_over() const noexcept FOC_LIFETIMEBOUND {
    return passed_over_;
  }

  [[nodiscard]] bool retune(const EncoderSettings& settings) {
    if (encoder_ == nullptr || api_ == nullptr) {
      return false;
    }
    constexpr std::uint32_t kPeakTimes = 2;
    // Only what changed is sent: a rate-control mode written again mid-stream can make
    // an encoder start its rate control afresh, or ignore what follows.
    EncoderSettings& now = setup_.settings;
    const std::uint32_t most = ceiling_bits();
    const std::uint32_t bits = std::min(settings.kbps * kBitsPerKilobit, most);
    notes_.clear();
    note_ids_.clear();
    if (settings.rate_control != now.rate_control) {
      apply("rate control (constant 0, variable 1, quality 3)", kAVEncCommonRateControlMode,
            mode_of(settings.rate_control));
    }
    if (!by_quality(settings.rate_control) &&
        (settings.kbps != now.kbps || settings.rate_control != now.rate_control)) {
      apply("bitrate", kAVEncCommonMeanBitRate, bits);
      if (settings.rate_control == RateControl::VariableBitrate) {
        apply("peak bitrate", kAVEncCommonMaxBitRate, std::min(bits * kPeakTimes, most));
      }
    }
    if (by_quality(settings.rate_control) &&
        (settings.quality != now.quality || settings.rate_control != now.rate_control)) {
      apply("quality", kAVEncCommonQuality, settings.quality);
      apply("peak bitrate (the level's ceiling)", kAVEncCommonMaxBitRate, most);
    }
    if (settings.keyframe_seconds != now.keyframe_seconds) {
      apply("keyframe interval (frames)", kAVEncMPVGOPSize,
            setup_.frames_per_second * std::max<std::uint32_t>(settings.keyframe_seconds, 1));
    }
    if (effort_of(settings) != effort_of(now)) {
      apply("quality vs speed", kAVEncCommonQualityVsSpeed, effort_of(settings));
    }
    now.rate_control = settings.rate_control;
    now.kbps = settings.kbps;
    now.quality = settings.quality;
    now.effort = settings.effort;
    now.keyframe_seconds = settings.keyframe_seconds;
    read_back();
    return std::ranges::all_of(notes_, [](const SettingNote& note) { return note.accepted; });
  }

  [[nodiscard]] bool encode(std::span<const std::byte> nv12, bool key, std::vector<EncodedFrame>& out) {
    if (encoder_ == nullptr) {
      return false;
    }
    return feed(gpu_ ? texture_sample_of(nv12) : sample_of(nv12), key, out);
  }

  [[nodiscard]] bool encode(ID3D11Texture2D& nv12, bool key, std::vector<EncodedFrame>& out) {
    if (encoder_ == nullptr) {
      return false;
    }
    if (!gpu_) {
      return fail("A picture on the graphics card was given to an encoder that takes them from memory.");
    }
    const auto wrapping = std::chrono::steady_clock::now();
    const ComPtr<IMFSample> sample = sample_of_texture(nv12);
    hand_over_ = HandOver{};
    hand_over_.wrap_us = micros_since(wrapping);
    return feed(sample, key, out);
  }

  [[nodiscard]] HandOver last_hand_over() const noexcept { return hand_over_; }
  [[nodiscard]] std::uint64_t unpooled() const noexcept { return unpooled_; }

  [[nodiscard]] bool set_frame_quantiser(std::uint32_t qp) {
    if (qp == frame_qp_) {
      return true;
    }
    frame_qp_ = qp;
    if (api_ == nullptr || qp == 0) {
      return api_ != nullptr;
    }
    VARIANT setting{};
    setting.vt = VT_UI8;  // NOLINT(cppcoreguidelines-pro-type-union-access): VARIANT is a union by its nature
    setting.ullVal = qp;  // NOLINT(cppcoreguidelines-pro-type-union-access): VARIANT is a union by its nature
    return api_->SetValue(&kAVEncVideoEncodeQP, &setting) >= 0;
  }

  [[nodiscard]] static std::uint32_t micros_since(std::chrono::steady_clock::time_point from) noexcept {
    return static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - from)
            .count());
  }

  [[nodiscard]] ID3D11Device* device() const noexcept { return gpu_ ? device_.Get() : nullptr; }
  [[nodiscard]] std::optional<std::uint64_t> card() const noexcept { return gpu_ ? card_ : std::nullopt; }

  // Hands a picture to the encoder.
  [[nodiscard]] bool feed(const ComPtr<IMFSample>& picture, bool key, std::vector<EncodedFrame>& out) {
    if (picture == nullptr) {
      return fail("A picture could not be handed to the encoder.");
    }
    if (key) {
      set_number(api_.Get(), kAVEncVideoForceKeyFrame, 1);
    }
    if (frame_qp_ != 0) {
      (void)picture->SetUINT64(MFSampleExtension_VideoEncodeQP, frame_qp_);
    }
    if (events_ != nullptr) {
      // An encoder of this kind says when it wants a picture: wait for that.
      const auto waiting = std::chrono::steady_clock::now();
      while (wanted_ == 0) {
        if (pump(true, out) != Pumped::Something) {
          return fail("The encoder stopped answering (0x" +
                      hex_of(static_cast<std::uint32_t>(last_failure_)) + ").");
        }
      }
      --wanted_;
      const auto giving = std::chrono::steady_clock::now();
      hand_over_.wait_us = micros_since(waiting);
      ULONG64 cycles_before = 0;
      ULONG64 cycles_after = 0;
      QueryThreadCycleTime(GetCurrentThread(), &cycles_before);
      if (encoder_->ProcessInput(0, picture.Get(), 0) < 0) {
        return fail("The encoder refused a picture.");
      }
      QueryThreadCycleTime(GetCurrentThread(), &cycles_after);
      const auto taking = std::chrono::steady_clock::now();
      hand_over_.give_us = micros_since(giving);
      constexpr ULONG64 kThousand = 1000;
      hand_over_.give_kcycles = static_cast<std::uint32_t>((cycles_after - cycles_before) / kThousand);
      // Whatever it has ready now, without waiting.
      for (Pumped result = pump(false, out); result == Pumped::Something; result = pump(false, out)) {
      }
      hand_over_.take_us = micros_since(taking);
    } else {
      HRESULT given = encoder_->ProcessInput(0, picture.Get(), 0);
      if (given == MF_E_NOTACCEPTING) {
        take_all(out);
        given = encoder_->ProcessInput(0, picture.Get(), 0);
      }
      if (given < 0) {
        return fail("The encoder refused a picture.");
      }
      take_all(out);
    }
    ++fed_;
    return encoder_ != nullptr;
  }

  void collect(std::vector<EncodedFrame>& out) {
    if (encoder_ == nullptr) {
      return;
    }
    if (events_ != nullptr) {
      for (Pumped result = pump(false, out); result == Pumped::Something; result = pump(false, out)) {
      }
    } else {
      take_all(out);
    }
  }

  void finish(std::vector<EncodedFrame>& out) {
    // An encoder that never finishes must not hang the stream: it gets this many
    // answers to do so.
    constexpr int kMostAnswers = 4096;
    if (encoder_ == nullptr) {
      return;
    }
    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    encoder_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    if (events_ != nullptr) {
      drained_ = false;
      for (int answers = 0; answers < kMostAnswers && !drained_; ++answers) {
        if (pump(true, out) != Pumped::Something) {
          break;
        }
      }
    } else {
      take_all(out);
    }
    close();
  }

 private:
  enum class Pumped : std::uint8_t { Something, Nothing, Failed };
  enum class Taken : std::uint8_t { Frame, Again, NoMore, Failed };

  bool fail(std::string why) {
    problem_ = std::move(why);
    close();
    return false;
  }

  void close() {
    if (encoder_ != nullptr) {
      encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
      // An encoder that works on its own threads is shut down while it is still held
      // (Media Foundation's rule for one), not only by its last release.
      if (ComPtr<IMFShutdown> shutdown; encoder_.As(&shutdown) >= 0) {
        shutdown->Shutdown();
      }
    }
    events_.Reset();
    api_.Reset();
    if (activation_ != nullptr) {
      activation_->ShutdownObject();
    }
    // A hardware one is not released here: kept a short while first (see rest()).
    if (hardware_ && (encoder_ != nullptr || activation_ != nullptr)) {
      rest(std::move(encoder_), std::move(activation_), manager_, device_);
    }
    encoder_.Reset();
    activation_.Reset();
    // The encoder is gone: its device and textures with it, and the pool of pictures.
    for (ComPtr<ID3D11Texture2D>& texture : textures_) {
      texture.Reset();
    }
    pool_.Reset();
    next_texture_ = 0;
    manager_.Reset();
    context_.Reset();
    device_.Reset();
    gpu_ = false;
  }

  // The effort the encoder is given: the software one its fastest, when so set up.
  [[nodiscard]] std::uint32_t effort_of(const EncoderSettings& settings) const noexcept {
    return !hardware_ && setup_.software_fastest ? 0U : settings.effort;
  }

  // Tries the hardware encoders, or the software ones, in Windows' order of
  // preference, until one starts and takes our settings.
  [[nodiscard]] bool open(bool hardware) {
    // In Windows' order - or, asked for, those of one vendor first.
    Activations candidates;
    Activations others;
    for (const ComPtr<IMFActivate>& found : encoders_found(setup_.codec, hardware)) {
      const bool preferred =
          hardware && !setup_.prefer_vendor.empty() &&
          text_of(*found.Get(), MFT_ENUM_HARDWARE_VENDOR_ID_Attribute).find(setup_.prefer_vendor) !=
              std::string::npos;
      (preferred || setup_.prefer_vendor.empty() ? candidates : others).push_back(found);
    }
    candidates.insert(candidates.end(), others.begin(), others.end());
    for (const ComPtr<IMFActivate>& candidate : candidates) {
      const std::optional<std::uint64_t> card = hardware ? card_of_encoder(*candidate.Get()) : std::nullopt;
      if (card && encoder_refused(*card, setup_.codec)) {
        passed_over_.push_back(
            std::format("{} refused before in this session: not tried again", name_of(*candidate.Get())));
        continue;
      }
      // Its card's device first: a card that is asleep (the second one of a laptop) is
      // woken by it, and its encoder cannot be created before that.
      if (setup_.on_gpu && hardware) {
        make_device(*candidate.Get());
      }
      void* created = nullptr;
      if (const HRESULT activated = candidate->ActivateObject(IID_IMFTransform, &created);
          activated < 0 || created == nullptr) {
        if (card) {
          remember_refusal(*card, setup_.codec);
        }
        passed_over_.push_back(std::format("{} could not be created (0x{:08X})", name_of(*candidate.Get()),
                                           static_cast<std::uint32_t>(activated)));
        continue;
      }
      encoder_.Attach(static_cast<IMFTransform*>(created));
      activation_ = candidate;
      hardware_ = hardware;
      refusal_.clear();
      if (configure()) {
        name_ = name_of(*candidate.Get());
        return true;
      }
      passed_over_.push_back(std::format("{} {}", name_of(*candidate.Get()),
                                         refusal_.empty() ? std::string("could not be set up") : refusal_));
      close();
      hardware_ = false;
    }
    return false;
  }

  // Settings first, then the output format, then the input format: the order the
  // encoders need.
  [[nodiscard]] bool configure() {
    ComPtr<IMFAttributes> attributes;
    UINT32 asynchronous = 0;
    if (encoder_->GetAttributes(&attributes) >= 0 && attributes != nullptr &&
        attributes->GetUINT32(MF_TRANSFORM_ASYNC, &asynchronous) >= 0 && asynchronous != 0) {
      attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, 1);
    }
    // The graphics device first, before any setting or format (as Chromium does).
    gpu_ = false;
    if (manager_ != nullptr) {
      // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the message carries a pointer
      const auto manager = reinterpret_cast<ULONG_PTR>(manager_.Get());
      // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
      const HRESULT taken = encoder_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, manager);
      gpu_ = taken >= 0;
      note_gpu(gpu_ ? "the encoder took the device" : "the encoder refused the device", taken);
      if (!gpu_) {
        (void)encoder_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);  // back to memory input
      }
    }
    (void)encoder_.As(&api_);
    const std::uint32_t bits = setup_.settings.kbps * kBitsPerKilobit;
    notes_.clear();
    note_ids_.clear();
    apply_rate(bits);
    apply("keyframe interval (frames)", kAVEncMPVGOPSize,
          setup_.frames_per_second * std::max<std::uint32_t>(setup_.settings.keyframe_seconds, 1));
    apply("quality vs speed", kAVEncCommonQualityVsSpeed, effort_of(setup_.settings));
    apply("low latency", kAVLowLatencyMode, setup_.settings.low_latency ? 1U : 0U, true);
    if (setup_.settings.references > 0) {
      apply("reference frames", kAVEncVideoMaxNumRefFrame, setup_.settings.references);
    }
    if (setup_.worker_threads > 0) {
      apply("worker threads", kAVEncNumWorkerThreads, setup_.worker_threads);
    }
    if (setup_.settings.scene_detection > 0) {
      apply("scene detection", kAVEncMPVSceneDetection, setup_.settings.scene_detection);
    }
    // Frames leave in the order pictures went in: the stream carries no reordering.
    apply("B-frames", kAVEncMPVDefaultBPictureCount, 0);

    const bool hevc = setup_.codec == Codec::Hevc;
    const bool ten = ten_bit();
    const ComPtr<IMFMediaType> output = picture_type(hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264, setup_);
    const ComPtr<IMFMediaType> input = picture_type(ten ? MFVideoFormat_P010 : MFVideoFormat_NV12, setup_);
    if (output == nullptr || input == nullptr) {
      return false;
    }
    output->SetUINT32(MF_MT_AVG_BITRATE, std::min(bits, ceiling_bits()));
    profile_ = profile_of(hevc, ten);
    output->SetUINT32(MF_MT_MPEG2_PROFILE, profile_);
    // The level as well (level_limits.h): the lowest the picture's size and rate fit, so
    // that the stream says what a decoder must handle - and an encoder that keeps to the
    // level it is given keeps to its bitrate too. What it wrote is read back below.
    level_ =
        level_for(hevc, setup_.width, setup_.height, setup_.frames_per_second, setup_.settings.level).idc;
    output->SetUINT32(MF_MT_MPEG2_LEVEL, level_);
    if (const HRESULT taken = encoder_->SetOutputType(0, output.Get(), 0); taken < 0) {
      refusal_ = std::format("did not take the picture's format as its output (0x{:08X})",
                             static_cast<std::uint32_t>(taken));
      return false;
    }
    if (const HRESULT taken = encoder_->SetInputType(0, input.Get(), 0); taken < 0) {
      refusal_ = std::format("did not take {} pictures as its input (0x{:08X})", ten ? "P010" : "NV12",
                             static_cast<std::uint32_t>(taken));
      return false;
    }
    if (ten && !gpu_) {
      refusal_ = "did not take the graphics device: 10-bit pictures come only as textures";
      return false;
    }
    if (!gpu_) {
      make_pool(*input.Get());
    }
    read_back();
    note_level();
    note_profile();
    if (asynchronous != 0 && encoder_.As(&events_) < 0) {
      return false;
    }
    encoder_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
  }

  // How the bits are spent: a constant bitrate; a variable one (the bitrate on average,
  // up to twice it); or a quality (0-100) with the bitrate following.
  // Whether the encoder itself runs in quality mode (CappedQuality: the cap is the rate guard's).
  [[nodiscard]] static bool by_quality(RateControl rate) noexcept {
    return rate == RateControl::Quality || rate == RateControl::CappedQuality;
  }
  [[nodiscard]] static std::uint32_t mode_of(RateControl rate) noexcept {
    switch (rate) {
      case RateControl::ConstantBitrate:
        return eAVEncCommonRateControlMode_CBR;
      case RateControl::VariableBitrate:
        return eAVEncCommonRateControlMode_PeakConstrainedVBR;
      case RateControl::Quality:
      case RateControl::CappedQuality:
        return eAVEncCommonRateControlMode_Quality;
    }
    return eAVEncCommonRateControlMode_CBR;
  }

  // The most bits a second this stream may carry, whatever the mode: its level's ceiling
  // (level_limits.h).
  [[nodiscard]] std::uint32_t ceiling_bits() const noexcept {
    const std::uint32_t by_level = ceiling_kbps(setup_.codec == Codec::Hevc, setup_.width, setup_.height,
                                                setup_.frames_per_second, setup_.settings.level);
    return (setup_.settings.ceiling_kbps != 0 ? setup_.settings.ceiling_kbps : by_level) * kBitsPerKilobit;
  }

  // In every mode the stream is given a ceiling. A bitrate asked for above it is brought
  // down to it; a variable one peaks at twice its average or at the ceiling, whichever
  // is less; and a quality - "the bitrate following" - follows up to the ceiling and no
  // further (until 0.0.74 it followed anywhere: see level_limits.h). Whether an encoder
  // keeps to a peak in quality mode is its own affair - the pipeline watches what each
  // second weighed and says so if it does not.
  void apply_rate(std::uint32_t asked) {
    constexpr std::uint32_t kPeakTimes = 2;
    const std::uint32_t most = ceiling_bits();
    const std::uint32_t bits = std::min(asked, most);
    switch (setup_.settings.rate_control) {
      case RateControl::ConstantBitrate:
        apply("rate control (constant 0)", kAVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
        apply("bitrate", kAVEncCommonMeanBitRate, bits);
        break;
      case RateControl::VariableBitrate:
        apply("rate control (variable 1)", kAVEncCommonRateControlMode,
              eAVEncCommonRateControlMode_PeakConstrainedVBR);
        apply("bitrate", kAVEncCommonMeanBitRate, bits);
        apply("peak bitrate", kAVEncCommonMaxBitRate, std::min(bits * kPeakTimes, most));
        break;
      case RateControl::Quality:
      case RateControl::CappedQuality:
        apply("rate control (quality 3)", kAVEncCommonRateControlMode, eAVEncCommonRateControlMode_Quality);
        apply("quality", kAVEncCommonQuality, setup_.settings.quality);
        apply("peak bitrate (the ceiling)", kAVEncCommonMaxBitRate, most);
        // And the decoder's buffer the peak is reckoned against: a second at the ceiling
        // (the level's own buffer is about that), so that one second may not borrow from
        // the next.
        apply("buffer (bits, a second at the ceiling)", kAVEncCommonBufferSize, most);
        break;
    }
  }

  // Gives the encoder one setting and notes whether it took it.
  void apply(std::string_view name, const GUID& which, std::uint32_t value, bool flag = false) {
    SettingNote note{.name = name, .wanted = value, .accepted = false, .now = std::nullopt};
    if (api_ != nullptr) {
      VARIANT setting = flag ? flag_value(value != 0) : number_value(value);
      note.accepted = api_->SetValue(&which, &setting) >= 0;  // one that does not know it keeps its own
    }
    notes_.push_back(note);
    note_ids_.push_back(which);
  }

  // The level asked for and the one the encoder's output type has now (an encoder may
  // put another, or leave it out): among the settings' notes, for the Codec page.
  void note_level() {
    SettingNote note{.name = "level (stream's number: H.264 x10, HEVC x30)",
                     .wanted = level_,
                     .accepted = false,
                     .now = std::nullopt};
    ComPtr<IMFMediaType> current;
    UINT32 level = 0;
    if (encoder_->GetOutputCurrentType(0, &current) >= 0 && current != nullptr &&
        current->GetUINT32(MF_MT_MPEG2_LEVEL, &level) >= 0) {
      note.now = level;
      note.accepted = level == level_;
    }
    notes_.push_back(note);
    note_ids_.push_back(GUID{});
  }

  // HEVC at 10 bits asked for (H.264 is never).
  [[nodiscard]] bool ten_bit() const noexcept {
    return setup_.codec == Codec::Hevc && setup_.depth == Depth::Ten;
  }

  // The profile asked for and the one the output type has now, as note_level.
  void note_profile() {
    SettingNote note{.name = "profile (H.264 High 100; HEVC Main 1, Main10 2)",
                     .wanted = profile_,
                     .accepted = false,
                     .now = std::nullopt};
    ComPtr<IMFMediaType> current;
    UINT32 profile = 0;
    if (encoder_->GetOutputCurrentType(0, &current) >= 0 && current != nullptr &&
        current->GetUINT32(MF_MT_MPEG2_PROFILE, &profile) >= 0) {
      note.now = profile;
      note.accepted = profile == profile_;
    }
    notes_.push_back(note);
    note_ids_.push_back(GUID{});
  }

  // What each setting is now, the formats being set (some encoders reset settings then).
  void read_back() {
    if (api_ == nullptr) {
      return;
    }
    for (std::size_t index = 0; index < notes_.size(); ++index) {
      if (note_ids_.at(index) == GUID{}) {
        continue;  // (the level: an attribute of the output type, read in note_level)
      }
      VARIANT value{};
      if (api_->GetValue(&note_ids_.at(index), &value) >= 0) {
        notes_.at(index).now = number_of(value);
      }
      VariantClear(&value);
    }
  }

  // Windows hands out its objects and blobs through untyped pointers.
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
  // The encoder's own graphics device: on the adapter the encoder runs on (it says
  // which), shared with it through a DXGI device manager. Without it: memory input.
  void make_device(IMFActivate& encoder) {
    manager_.Reset();
    device_.Reset();
    card_.reset();
    gpu_note_.clear();
    // Only on the card the encoder says it runs on (Chromium: "don't rely on MFT
    // rejecting the device manager"); one that does not say gets pictures in memory.
    LUID adapter_id{};
    if (const HRESULT read = encoder.GetBlob(MFT_ENUM_ADAPTER_LUID, reinterpret_cast<UINT8*>(&adapter_id),
                                             sizeof(adapter_id), nullptr);
        read < 0) {
      note_gpu("the encoder does not say which graphics card it runs on", read);
      return;
    }
    ComPtr<IDXGIFactory1> factory;
    if (const HRESULT made =
            CreateDXGIFactory1(IID_IDXGIFactory1, reinterpret_cast<void**>(factory.GetAddressOf()));
        made < 0) {
      note_gpu("the graphics cards could not be listed", made);
      return;
    }
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT index = 0; factory->EnumAdapters1(index, adapter.ReleaseAndGetAddressOf()) >= 0; ++index) {
      DXGI_ADAPTER_DESC1 description{};
      adapter->GetDesc1(&description);
      if (description.AdapterLuid.LowPart == adapter_id.LowPart &&
          description.AdapterLuid.HighPart == adapter_id.HighPart) {
        break;
      }
    }
    if (adapter == nullptr) {
      note_gpu("no graphics card matches the encoder's", 0);
      return;
    }
    card_ = card_id(adapter_id);
    const UINT flags = static_cast<UINT>(D3D11_CREATE_DEVICE_VIDEO_SUPPORT) |
                       static_cast<UINT>(D3D11_CREATE_DEVICE_BGRA_SUPPORT);
    if (const HRESULT made =
            D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, nullptr, 0,
                              D3D11_SDK_VERSION, device_.GetAddressOf(), nullptr, context_.GetAddressOf());
        made < 0) {
      note_gpu("the graphics device could not be made", made);
      return;
    }
    ComPtr<ID3D10Multithread> threads;
    if (device_.As(&threads) >= 0) {
      threads->SetMultithreadProtected(TRUE);  // the encoder uses it from its own threads
    }
    if (ComPtr<IDXGIDevice> dxgi; setup_.gpu_priority != 0 && device_.As(&dxgi) >= 0) {
      priority_result_ = dxgi->SetGPUThreadPriority(setup_.gpu_priority);
    }
    UINT token = 0;
    if (MFCreateDXGIDeviceManager(&token, manager_.GetAddressOf()) < 0 ||
        manager_->ResetDevice(device_.Get(), token) < 0) {
      note_gpu("the device manager could not be made", 0);
      manager_.Reset();
      device_.Reset();
      context_.Reset();
    }
  }

  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)

  // A picture from memory (NV12, or P010 at 10 bits), uploaded into the next texture of the
  // ring and stamped with its time.
  [[nodiscard]] ComPtr<IMFSample> texture_sample_of(std::span<const std::byte> nv12) {
    const Depth depth = ten_bit() ? Depth::Ten : Depth::Eight;
    if (nv12.size() < picture_bytes(depth, setup_.width, setup_.height)) {
      return nullptr;
    }
    ComPtr<ID3D11Texture2D>& texture = textures_.at(next_texture_);
    next_texture_ = (next_texture_ + 1) % kTextureRing;
    if (texture == nullptr) {
      D3D11_TEXTURE2D_DESC description{};
      description.Width = setup_.width;
      description.Height = setup_.height;
      description.MipLevels = 1;
      description.ArraySize = 1;
      description.Format = depth == Depth::Ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
      description.SampleDesc.Count = 1;
      description.Usage = D3D11_USAGE_DEFAULT;
      if (device_->CreateTexture2D(&description, nullptr, texture.GetAddressOf()) < 0) {
        return nullptr;
      }
    }
    // Both planes, one after the other, rows `width` samples apart (as NV12 and P010 are laid
    // out: P010's samples two bytes each).
    const UINT row_bytes = setup_.width * (depth == Depth::Ten ? 2U : 1U);
    context_->UpdateSubresource(texture.Get(), 0, nullptr, nv12.data(), row_bytes, 0);
    return sample_of_texture(*texture.Get());
  }

  // A picture on the encoder's card, as Media Foundation carries one, stamped with its
  // time. (Keeping one sample per texture instead was measured: ProcessInput costs the
  // same - tests/test_encoder_hand_over.cpp.)
  [[nodiscard]] ComPtr<IMFSample> sample_of_texture(ID3D11Texture2D& texture) const {
    ComPtr<IMFMediaBuffer> buffer;
    ComPtr<IMFSample> sample;
    if (MFCreateDXGISurfaceBuffer(IID_ID3D11Texture2D, &texture, 0, FALSE, &buffer) < 0 ||
        MFCreateSample(&sample) < 0 || sample->AddBuffer(buffer.Get()) < 0) {
      return nullptr;
    }
    DWORD length = 0;
    if (buffer->GetMaxLength(&length) >= 0) {
      buffer->SetCurrentLength(length);  // some encoders want it said
    }
    const LONGLONG rate = setup_.frames_per_second;
    sample->SetSampleTime((static_cast<LONGLONG>(fed_) * kTicksPerSecond) / rate);
    sample->SetSampleDuration(kTicksPerSecond / rate);
    return sample;
  }

  void note_gpu(std::string_view what, HRESULT result) {
    gpu_note_ = std::string(what);
    if (result != 0) {
      gpu_note_ += " (0x" + hex_of(static_cast<std::uint32_t>(result)) + ")";
    }
  }

  [[nodiscard]] static std::string hex_of(std::uint32_t value) {
    constexpr std::array<char, 16> kDigits{'0', '1', '2', '3', '4', '5', '6', '7',
                                           '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
    constexpr unsigned kNibble = 4;
    constexpr std::uint32_t kLow = 0xF;
    std::string text(8, '0');
    for (std::size_t index = text.size(); index > 0; --index) {
      text.at(index - 1) = kDigits.at(value & kLow);
      value >>= kNibble;
    }
    return text;
  }

  // The pictures an encoder that takes them from memory is given: samples of its input
  // format from Media Foundation's allocator, each back in the pool once the encoder has let
  // it go - not a buffer made for every picture (at 1080p60 a fresh 3.1 MB, 60 times a
  // second: 52,700 page faults a second, measured 2026-12-04). Enough for the pictures it
  // holds at once and the one being filled.
  void make_pool(IMFMediaType& input) {
    constexpr DWORD kFirst = 2;
    constexpr DWORD kMost = 8;
    ComPtr<IMFVideoSampleAllocatorEx> pool;
    if (MFCreateVideoSampleAllocatorEx(
            IID_IMFVideoSampleAllocatorEx,
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
            reinterpret_cast<void**>(pool.GetAddressOf())) < 0 ||
        pool->InitializeSampleAllocatorEx(kFirst, kMost, nullptr, &input) < 0) {
      pool_.Reset();  // (the pictures get buffers of their own, as before)
      return;
    }
    pool_ = std::move(pool);
  }

  // `nv12` (the rows one after another) into a pooled sample's buffer, row by row at its
  // pitch. Null if the pool has none free (the encoder holds them all) or cannot be written.
  [[nodiscard]] ComPtr<IMFSample> pooled(std::span<const std::byte> nv12) {
    ComPtr<IMFSample> sample;
    if (pool_ == nullptr || pool_->AllocateSample(&sample) < 0 || sample == nullptr) {
      return nullptr;
    }
    ComPtr<IMFMediaBuffer> buffer;
    ComPtr<IMF2DBuffer2> surface;
    if (sample->GetBufferByIndex(0, &buffer) < 0 || buffer.As(&surface) < 0) {
      return nullptr;
    }
    BYTE* top_row = nullptr;
    LONG pitch = 0;
    BYTE* memory = nullptr;
    DWORD length = 0;
    if (surface->Lock2DSize(MF2DBuffer_LockFlags_Write, &top_row, &pitch, &memory, &length) < 0) {
      return nullptr;
    }
    const std::size_t width = setup_.width;
    const std::size_t rows = (std::size_t{setup_.height} * 3) / 2;  // the luma's rows, then the chroma's
    const auto stride = static_cast<std::size_t>(std::max<LONG>(pitch, 0));  // (bottom-up: not used)
    const auto before = static_cast<std::size_t>(std::max<std::ptrdiff_t>(std::distance(memory, top_row), 0));
    const std::size_t room = length > before ? length - before : 0;
    const bool fits = nv12.size() >= width * rows && stride >= width && stride * rows <= room;
    if (fits) {
      const std::span<BYTE> rows_out(top_row, stride * rows);
      for (std::size_t row = 0; row < rows; ++row) {
        std::memcpy(rows_out.subspan(row * stride, width).data(), nv12.subspan(row * width, width).data(),
                    width);
      }
    }
    surface->Unlock2D();
    if (!fits) {
      return nullptr;
    }
    (void)sample->DeleteItem(MFSampleExtension_VideoEncodeQP);  // (set again for this picture if wanted)
    return sample;
  }

  // The picture as Media Foundation carries one, stamped with its time: from the pool, or
  // (none free, or no pool) in a buffer of its own, counted (unpooled()).
  [[nodiscard]] ComPtr<IMFSample> sample_of(std::span<const std::byte> nv12) {
    ComPtr<IMFSample> sample = pooled(nv12);
    if (sample == nullptr) {
      ++unpooled_;
      ComPtr<IMFMediaBuffer> buffer;
      BYTE* room = nullptr;
      const auto bytes = static_cast<DWORD>(nv12.size());
      if (MFCreateMemoryBuffer(bytes, &buffer) < 0 || buffer->Lock(&room, nullptr, nullptr) < 0 ||
          room == nullptr) {
        return nullptr;
      }
      std::memcpy(room, nv12.data(), nv12.size());
      buffer->Unlock();
      buffer->SetCurrentLength(bytes);
      if (MFCreateSample(&sample) < 0 || sample->AddBuffer(buffer.Get()) < 0) {
        return nullptr;
      }
    }
    const LONGLONG rate = setup_.frames_per_second;
    sample->SetSampleTime((static_cast<LONGLONG>(fed_) * kTicksPerSecond) / rate);
    sample->SetSampleDuration(kTicksPerSecond / rate);
    return sample;
  }

  // Handles one thing the encoder has to say: "give me a picture", "a frame is
  // ready", "I have finished". Waits for it if `wait`.
  [[nodiscard]] Pumped pump(bool wait, std::vector<EncodedFrame>& out) {
    ComPtr<IMFMediaEvent> event;
    const HRESULT got = events_->GetEvent(wait ? 0 : MF_EVENT_FLAG_NO_WAIT, &event);
    if (got == MF_E_NO_EVENTS_AVAILABLE) {
      return Pumped::Nothing;
    }
    MediaEventType type = MEUnknown;
    if (got < 0 || event == nullptr || event->GetType(&type) < 0) {
      last_failure_ = got;
      return Pumped::Failed;
    }
    HRESULT status = S_OK;
    if (event->GetStatus(&status) >= 0 && status < 0) {
      last_failure_ = status;  // an error event (MEError and the like)
      return Pumped::Failed;
    }
    if (type == METransformNeedInput) {
      ++wanted_;
    } else if (type == METransformHaveOutput) {
      Taken taken = take(out);
      while (taken == Taken::Again) {
        taken = take(out);
      }
      if (taken == Taken::Failed) {
        return Pumped::Failed;
      }
    } else if (type == METransformDrainComplete) {
      drained_ = true;
    }
    return Pumped::Something;
  }

  // For an encoder that is simply asked: every frame it has ready.
  void take_all(std::vector<EncodedFrame>& out) {
    for (Taken taken = take(out); taken == Taken::Frame || taken == Taken::Again; taken = take(out)) {
    }
  }

  // Takes one encoded frame from the encoder, if it has one.
  [[nodiscard]] Taken take(std::vector<EncodedFrame>& out) {
    MFT_OUTPUT_STREAM_INFO info{};
    encoder_->GetOutputStreamInfo(0, &info);
    const DWORD provides = static_cast<DWORD>(MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) |
                           static_cast<DWORD>(MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES);
    MFT_OUTPUT_DATA_BUFFER data{};
    ComPtr<IMFSample> ours;
    if ((info.dwFlags & provides) == 0) {
      // It wants somewhere to put the frame.
      ComPtr<IMFMediaBuffer> room;
      const DWORD size = info.cbSize != 0 ? info.cbSize : setup_.width * setup_.height * 2;
      if (MFCreateSample(&ours) < 0 || MFCreateMemoryBuffer(size, &room) < 0 ||
          ours->AddBuffer(room.Get()) < 0) {
        return Taken::Failed;
      }
      data.pSample = ours.Get();
    }
    DWORD status = 0;
    const HRESULT result = encoder_->ProcessOutput(0, 1, &data, &status);
    ComPtr<IMFSample> frame;
    if (ours != nullptr) {
      frame = std::move(ours);
    } else {
      frame.Attach(data.pSample);  // the encoder's own: ours to release
    }
    if (data.pEvents != nullptr) {
      data.pEvents->Release();
    }
    if (result == MF_E_TRANSFORM_NEED_MORE_INPUT) {
      return Taken::NoMore;
    }
    if (result == MF_E_TRANSFORM_STREAM_CHANGE) {
      // It has settled the details of its output format: accept them (as Chromium does,
      // whatever it answers). An encoder that says when output is ready says so again;
      // one that is simply asked, is asked again.
      // The profile asked for kept, though: one that offers its first type at 8 bits must
      // not quietly leave Main10 (the stream's own parameters say what it became).
      ComPtr<IMFMediaType> settled;
      if (encoder_->GetOutputAvailableType(0, 0, &settled) >= 0) {
        if (profile_ != 0) {
          settled->SetUINT32(MF_MT_MPEG2_PROFILE, profile_);
        }
        (void)encoder_->SetOutputType(0, settled.Get(), 0);
      }
      return events_ != nullptr ? Taken::NoMore : Taken::Again;
    }
    if (result < 0 || frame == nullptr) {
      last_failure_ = result < 0 ? result : E_POINTER;
      return Taken::Failed;
    }
    if (!read(*frame.Get(), out)) {
      last_failure_ = E_NOT_VALID_STATE;  // the frame's bytes could not be read
      return Taken::Failed;
    }
    return Taken::Frame;
  }

  [[nodiscard]] bool read(IMFSample& sample, std::vector<EncodedFrame>& out) const {
    constexpr UINT64 kLowWord = 0xFFFF;
    ComPtr<IMFMediaBuffer> buffer;
    BYTE* bytes = nullptr;
    DWORD length = 0;
    if (sample.ConvertToContiguousBuffer(&buffer) < 0 || buffer->Lock(&bytes, nullptr, &length) < 0 ||
        bytes == nullptr) {
      return false;
    }
    EncodedFrame frame;
    const std::span<const std::byte> encoded = std::as_bytes(std::span(bytes, length));
    frame.bytes = setup_.ring != nullptr ? setup_.ring->copy(encoded)
                                         : RingBytes(std::vector<std::byte>(encoded.begin(), encoded.end()));
    buffer->Unlock();
    LONGLONG time = 0;
    if (sample.GetSampleTime(&time) >= 0 && time >= 0) {
      const LONGLONG rate = setup_.frames_per_second;
      frame.number = static_cast<std::uint64_t>(((time * rate) + (kTicksPerSecond / 2)) / kTicksPerSecond);
    }
    UINT32 clean = 0;
    frame.key = sample.GetUINT32(MFSampleExtension_CleanPoint, &clean) >= 0 && clean != 0;
    UINT64 quantiser = 0;
    if (sample.GetUINT64(MFSampleExtension_VideoEncodeQP, &quantiser) >= 0) {
      frame.quantiser = static_cast<std::uint32_t>(quantiser & kLowWord);
    }
    out.push_back(std::move(frame));
    return true;
  }

  MediaFoundation media_;
  Setup setup_;
  ComPtr<IMFActivate> activation_;
  ComPtr<IMFTransform> encoder_;
  ComPtr<IMFMediaEventGenerator> events_;  // only for an encoder that says when it wants pictures
  ComPtr<ICodecAPI> api_;
  // Direct3D input (Setup::on_gpu): the encoder's graphics device, the manager it was
  // given, and a ring of NV12 textures pictures from memory are uploaded into.
  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext> context_;
  ComPtr<IMFDXGIDeviceManager> manager_;
  std::array<ComPtr<ID3D11Texture2D>, kTextureRing> textures_;
  std::size_t next_texture_ = 0;
  std::optional<std::uint64_t> card_;  // the card device_ is on
  std::uint32_t level_ = 0;            // the level asked for (level_idc), see configure()
  std::uint32_t profile_ = 0;          // the profile asked for (MF_MT_MPEG2_PROFILE), see configure()
  std::uint32_t frame_qp_ = 0;         // the pictures' quantiser (set_frame_quantiser); 0: the encoder's
  std::string problem_;
  std::string name_;
  std::uint64_t fed_ = 0;  // pictures given so far
  unsigned wanted_ = 0;    // pictures the encoder has asked for and not yet been given
  bool hardware_ = false;
  bool gpu_ = false;
  ComPtr<IMFVideoSampleAllocatorEx> pool_;  // pictures from memory: see make_pool
  std::uint64_t unpooled_ = 0;              // pictures that got a buffer of their own (the pool empty)
  HRESULT last_failure_ = S_OK;             // why the encoder last stopped answering
  std::string gpu_note_;                    // how setting up the graphics device went
  std::optional<HRESULT> priority_result_;  // Setup::gpu_priority, as Windows answered it
  std::vector<SettingNote> notes_;          // the settings asked for and what became of them
  std::vector<std::string> passed_over_;    // encoders tried before the one in use, and why not each
  std::string refusal_;                     // why configure() last failed
  std::vector<GUID> note_ids_;              // which setting each note is
  bool drained_ = false;
  HandOver hand_over_;  // the last encode()'s, step by step
};

VideoEncoder::VideoEncoder() : impl_(std::make_unique<Impl>()) {}
VideoEncoder::~VideoEncoder() = default;

bool VideoEncoder::start(const Setup& setup) {
  return impl_->start(setup);
}
const std::string& VideoEncoder::problem() const noexcept {
  return impl_->problem();
}
const std::string& VideoEncoder::name() const noexcept {
  return impl_->name();
}
bool VideoEncoder::hardware() const noexcept {
  return impl_->hardware();
}
bool VideoEncoder::gpu() const noexcept {
  return impl_->gpu();
}
bool VideoEncoder::retune(const EncoderSettings& settings) {
  return impl_->retune(settings);
}
bool VideoEncoder::set_frame_quantiser(std::uint32_t qp) {
  return impl_->set_frame_quantiser(qp);
}
std::span<const std::string> VideoEncoder::passed_over() const noexcept {
  return impl_->passed_over();
}
std::span<const SettingNote> VideoEncoder::settings_taken() const noexcept {
  return impl_->settings_taken();
}
const std::string& VideoEncoder::gpu_note() const noexcept {
  return impl_->gpu_note();
}
std::optional<std::int32_t> VideoEncoder::gpu_priority_result() const noexcept {
  return impl_->priority_result();
}
ID3D11Device* VideoEncoder::device() const noexcept {
  return impl_->device();
}
std::optional<std::uint64_t> VideoEncoder::card() const noexcept {
  return impl_->card();
}
bool VideoEncoder::encode(ID3D11Texture2D& nv12, bool key, std::vector<EncodedFrame>& out) {
  return impl_->encode(nv12, key, out);
}
bool VideoEncoder::encode(std::span<const std::byte> nv12, bool key, std::vector<EncodedFrame>& out) {
  return impl_->encode(nv12, key, out);
}
void VideoEncoder::collect(std::vector<EncodedFrame>& out) {
  impl_->collect(out);
}
HandOver VideoEncoder::last_hand_over() const noexcept {
  return impl_->last_hand_over();
}
std::uint64_t VideoEncoder::unpooled() const noexcept {
  return impl_->unpooled();
}
void VideoEncoder::finish(std::vector<EncodedFrame>& out) {
  impl_->finish(out);
}

void set_encoder_rest(std::chrono::milliseconds rest) {
  Resting& place = resting();
  const MutexLock lock(place.mutex);
  place.rest = rest;
}

void let_resting_encoders_go() {
  Resting& place = resting();
  place.timer.stop();
  // Those still resting rest out their time first: let go at once, their queued work could
  // still meet freed memory - at the player's exit too.
  std::chrono::milliseconds longest{0};
  {
    const MutexLock lock(place.mutex);
    const auto now = std::chrono::steady_clock::now();
    for (const Resting::Kept& one : place.kept) {
      if (one.encoder != nullptr || one.activation != nullptr) {
        longest = std::max(
            longest, place.rest - std::chrono::duration_cast<std::chrono::milliseconds>(now - one.since));
      }
    }
  }
  if (longest.count() > 0) {
    Sleep(static_cast<DWORD>(longest.count()));
  }
  let_rested_go(true);
}

bool encoder_refused(std::uint64_t card, Codec codec) {
  Refusals& memory = refusals();
  const MutexLock lock(memory.mutex);
  const auto kept = std::span(memory.kept).first(std::min(memory.count, Refusals::kKept));
  return std::ranges::any_of(kept, [card, codec](const Refusals::Refusal& refusal) {
    return refusal.card == card && refusal.codec == codec;
  });
}

EncoderCards encoder_cards(Codec codec) {
  EncoderCards result;
  for (const ComPtr<IMFActivate>& found : encoders_found(codec, true)) {
    LUID adapter_id{};
    UINT32 size = 0;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): a blob of bytes
    if (found->GetBlob(MFT_ENUM_ADAPTER_LUID, reinterpret_cast<UINT8*>(&adapter_id), sizeof(adapter_id),
                       &size) < 0 ||
        size != sizeof(adapter_id)) {
      continue;
    }
    const std::uint64_t card = card_id(adapter_id);
    const auto listed = std::span(result.cards).first(result.count);
    if (result.count < result.cards.size() && std::ranges::find(listed, card) == listed.end()) {
      result.cards.at(result.count++) = card;
    }
  }
  result.software = codec == Codec::H264 && !encoders_found(codec, false).empty();
  return result;
}

}  // namespace foc::video
