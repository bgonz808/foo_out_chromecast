#include "encoder_catalog.h"

#include "core/net.h"

#include <Windows.h>

#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <objbase.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace foc::video {
namespace {

using Microsoft::WRL::ComPtr;

// COM and Media Foundation for the duration of one listing. A thread that already
// uses COM in another mode keeps its own; only what was started here is stopped.
class MediaFoundation {
 public:
  MediaFoundation() : com_(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), started_(MFStartup(MF_VERSION)) {}
  ~MediaFoundation() {
    if (started_ >= 0) {
      MFShutdown();
    }
    if (com_ >= 0) {
      CoUninitialize();
    }
  }
  MediaFoundation(const MediaFoundation&) = delete;
  MediaFoundation& operator=(const MediaFoundation&) = delete;
  MediaFoundation(MediaFoundation&&) = delete;
  MediaFoundation& operator=(MediaFoundation&&) = delete;

  [[nodiscard]] bool ready() const noexcept { return started_ >= 0; }

 private:
  HRESULT com_;
  HRESULT started_;
};

// A string Windows allocated for us.
std::string take_string(IMFActivate& from, const GUID& which) {
  wchar_t* text = nullptr;
  UINT32 length = 0;
  std::string result;
  if (from.GetAllocatedString(which, &text, &length) >= 0 && text != nullptr) {
    result = to_utf8(std::wstring_view(text, length));
  }
  CoTaskMemFree(text);
  return result;
}

EncoderInfo describe(IMFActivate& candidate, Codec codec, bool hardware) {
  EncoderInfo info;
  info.name = take_string(candidate, MFT_FRIENDLY_NAME_Attribute);
  info.vendor = take_string(candidate, MFT_ENUM_HARDWARE_VENDOR_ID_Attribute);
  info.codec = codec;
  info.hardware = hardware;
  // The interface is asked for by its identifier, not through the usual macro: the
  // macro relies on a compiler extension.
  void* created = nullptr;
  if (candidate.ActivateObject(IID_IMFTransform, &created) >= 0 && created != nullptr) {
    ComPtr<IMFTransform> transform;
    transform.Attach(static_cast<IMFTransform*>(created));
    info.starts = true;
    ComPtr<IMFAttributes> attributes;
    UINT32 textures = 0;
    if (transform->GetAttributes(&attributes) >= 0 && attributes != nullptr &&
        attributes->GetUINT32(MF_SA_D3D11_AWARE, &textures) >= 0) {
      info.takes_textures = textures != 0;
    }
    transform.Reset();
    candidate.ShutdownObject();
  }
  return info;
}

void append(std::vector<EncoderInfo>& into, Codec codec, bool hardware) {
  const MFT_REGISTER_TYPE_INFO output{
      .guidMajorType = MFMediaType_Video,
      .guidSubtype = codec == Codec::Hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264};
  const UINT32 kind =
      hardware ? static_cast<UINT32>(MFT_ENUM_FLAG_HARDWARE)
               : static_cast<UINT32>(MFT_ENUM_FLAG_SYNCMFT) | static_cast<UINT32>(MFT_ENUM_FLAG_ASYNCMFT);
  IMFActivate** found = nullptr;
  UINT32 count = 0;
  if (MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, kind | static_cast<UINT32>(MFT_ENUM_FLAG_SORTANDFILTER), nullptr,
                &output, &found, &count) < 0 ||
      found == nullptr) {
    return;
  }
  for (IMFActivate* candidate : std::span<IMFActivate*>(found, count)) {
    if (candidate == nullptr) {
      continue;
    }
    EncoderInfo info = describe(*candidate, codec, hardware);
    candidate->Release();
    // Windows lists some hardware encoders once per display output: keep one.
    const bool known = std::ranges::any_of(into, [&info](const EncoderInfo& other) {
      return other.name == info.name && other.vendor == info.vendor && other.codec == info.codec &&
             other.hardware == info.hardware;
    });
    if (!known) {
      into.push_back(std::move(info));
    }
  }
  CoTaskMemFree(static_cast<void*>(found));
}

const EncoderInfo* first_that_starts(std::span<const EncoderInfo> encoders, Codec codec,
                                     bool hardware) noexcept {
  const auto found = std::ranges::find_if(encoders, [codec, hardware](const EncoderInfo& encoder) {
    return encoder.starts && encoder.codec == codec && encoder.hardware == hardware;
  });
  return found == encoders.end() ? nullptr : &*found;
}

}  // namespace

std::string_view codec_name(Codec codec) noexcept {
  return codec == Codec::Hevc ? "HEVC" : "H.264";
}

std::vector<EncoderInfo> list_encoders() {
  std::vector<EncoderInfo> encoders;
  const MediaFoundation media_foundation;
  if (!media_foundation.ready()) {
    return encoders;
  }
  append(encoders, Codec::Hevc, true);
  append(encoders, Codec::H264, true);
  append(encoders, Codec::H264, false);
  append(encoders, Codec::Hevc, false);
  return encoders;
}

const EncoderInfo* choose_encoder(std::span<const EncoderInfo> encoders, bool device_plays_hevc) noexcept {
  if (device_plays_hevc) {
    if (const EncoderInfo* hevc = first_that_starts(encoders, Codec::Hevc, true); hevc != nullptr) {
      return hevc;
    }
  }
  if (const EncoderInfo* hardware = first_that_starts(encoders, Codec::H264, true); hardware != nullptr) {
    return hardware;
  }
  // Software HEVC is not offered: unmeasured, and far slower than software H.264.
  return first_that_starts(encoders, Codec::H264, false);
}

EncoderSettings default_settings(const EncoderInfo& encoder) noexcept {
  // Measured, 1080p60 (docs/video-backlog.md). The middle effort level is the best
  // of the three on both hardware encoders; a keyframe every two seconds costs
  // nothing measurable and is where a decoder recovers after an error; with a deep
  // buffer there is nothing to gain from low-latency mode.
  constexpr std::uint32_t kMediumEffort = 50;
  constexpr std::uint32_t kKeyframeSeconds = 2;
  EncoderSettings settings{.rate_control = RateControl::ConstantBitrate,
                           .kbps = 0,
                           .quality = 0,
                           .effort = kMediumEffort,
                           .keyframe_seconds = kKeyframeSeconds,
                           .low_latency = false};
  if (encoder.codec == Codec::Hevc) {
    // A smooth quality curve, and quality mode lifts the worst frames: quality 80
    // gave the same average as 4.5 Mbit/s constant with 8% fewer bits and a worst
    // frame 5.5 dB better. The bitrate is kept as the figure to fall back on.
    constexpr std::uint32_t kHevcQuality = 80;
    constexpr std::uint32_t kHevcKbps = 5000;
    settings.rate_control = RateControl::Quality;
    settings.quality = kHevcQuality;
    settings.kbps = kHevcKbps;
    return settings;
  }
  // H.264 has a cliff: 46.6 dB at 6 Mbit/s, 56.7 dB at 7. Variable and quality modes
  // spend less than asked and fall below it, so: constant, and safely above.
  constexpr std::uint32_t kH264Kbps = 8000;
  settings.kbps = kH264Kbps;
  return settings;
}

}  // namespace foc::video
