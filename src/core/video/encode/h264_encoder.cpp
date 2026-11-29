#include "h264_encoder.h"

#include "core/attributes.h"
#include "core/net.h"
#include "media_foundation.h"

#include <Windows.h>

#include <Mferror.h>
#include <codecapi.h>
#include <icodecapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <objbase.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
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
constexpr GUID kAVEncMPVGOPSize = {.Data1 = 0x95f31b26,
                                   .Data2 = 0x95a4,
                                   .Data3 = 0x41aa,
                                   .Data4 = {0x93, 0x03, 0x24, 0x6a, 0x7f, 0xc6, 0xee, 0xf1}};
constexpr GUID kAVEncCommonQualityVsSpeed = {.Data1 = 0x98332df8,
                                             .Data2 = 0x03cd,
                                             .Data3 = 0x476b,
                                             .Data4 = {0x89, 0xfa, 0x3f, 0x9e, 0x44, 0x2d, 0xec, 0x9f}};
constexpr GUID kAVLowLatencyMode = {.Data1 = 0x9c27891a,
                                    .Data2 = 0xed7a,
                                    .Data3 = 0x40e1,
                                    .Data4 = {0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee}};
constexpr GUID kAVEncVideoForceKeyFrame = {.Data1 = 0x398c1b98,
                                           .Data2 = 0x8353,
                                           .Data3 = 0x475a,
                                           .Data4 = {0x9e, 0xf2, 0x8f, 0x26, 0x5d, 0x26, 0x03, 0x45}};

std::string name_of(IMFActivate& candidate) {
  wchar_t* text = nullptr;
  UINT32 length = 0;
  std::string result;
  if (candidate.GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &text, &length) >= 0 && text != nullptr) {
    result = to_utf8(std::wstring_view(text, length));
  }
  CoTaskMemFree(text);
  return result;
}

// A picture format: `subtype` at this size and rate.
ComPtr<IMFMediaType> picture_type(const GUID& subtype, const H264Encoder::Setup& setup) {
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

void set_flag(ICodecAPI* api, const GUID& which, bool value) {
  if (api == nullptr) {
    return;
  }
  VARIANT setting{};
  setting.vt = VT_BOOL;
  setting.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
  (void)api->SetValue(&which, &setting);
}
// NOLINTEND(cppcoreguidelines-pro-type-union-access)

}  // namespace

class H264Encoder::Impl {
 public:
  [[nodiscard]] bool start(const Setup& setup) {
    problem_.clear();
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
    if ((setup.allow_hardware && open(true)) || open(false)) {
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

  [[nodiscard]] bool encode(std::span<const std::byte> nv12, bool key, std::vector<EncodedFrame>& out) {
    if (encoder_ == nullptr) {
      return false;
    }
    const ComPtr<IMFSample> picture = sample_of(nv12);
    if (picture == nullptr) {
      return fail("A picture could not be handed to the encoder.");
    }
    if (key) {
      set_number(api_.Get(), kAVEncVideoForceKeyFrame, 1);
    }
    if (events_ != nullptr) {
      // An encoder of this kind says when it wants a picture: wait for that.
      while (wanted_ == 0) {
        if (pump(true, out) != Pumped::Something) {
          return fail("The encoder stopped answering.");
        }
      }
      --wanted_;
      if (encoder_->ProcessInput(0, picture.Get(), 0) < 0) {
        return fail("The encoder refused a picture.");
      }
      // Whatever it has ready now, without waiting.
      for (Pumped result = pump(false, out); result == Pumped::Something; result = pump(false, out)) {
      }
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
    events_.Reset();
    api_.Reset();
    if (encoder_ != nullptr) {
      encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
      encoder_.Reset();
    }
    if (activation_ != nullptr) {
      activation_->ShutdownObject();
      activation_.Reset();
    }
  }

  // Tries the hardware encoders, or the software ones, in Windows' order of
  // preference, until one starts and takes our settings.
  [[nodiscard]] bool open(bool hardware) {
    const MFT_REGISTER_TYPE_INFO output{.guidMajorType = MFMediaType_Video,
                                        .guidSubtype = MFVideoFormat_H264};
    const UINT32 kind =
        hardware ? static_cast<UINT32>(MFT_ENUM_FLAG_HARDWARE) : static_cast<UINT32>(MFT_ENUM_FLAG_SYNCMFT);
    IMFActivate** found = nullptr;
    UINT32 count = 0;
    if (MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, kind | static_cast<UINT32>(MFT_ENUM_FLAG_SORTANDFILTER),
                  nullptr, &output, &found, &count) < 0 ||
        found == nullptr) {
      return false;
    }
    bool opened = false;
    for (IMFActivate* candidate : std::span<IMFActivate*>(found, count)) {
      if (candidate == nullptr) {
        continue;
      }
      if (!opened) {
        void* created = nullptr;
        if (candidate->ActivateObject(IID_IMFTransform, &created) >= 0 && created != nullptr) {
          encoder_.Attach(static_cast<IMFTransform*>(created));
          activation_ = candidate;
          if (configure()) {
            name_ = name_of(*candidate);
            hardware_ = hardware;
            opened = true;
          } else {
            close();
          }
        }
      }
      candidate->Release();
    }
    CoTaskMemFree(static_cast<void*>(found));
    return opened;
  }

  // Settings first, then the output format, then the input format: the order the
  // encoders need.
  [[nodiscard]] bool configure() {
    constexpr std::uint32_t kHighProfile = 100;  // eAVEncH264VProfile_High
    ComPtr<IMFAttributes> attributes;
    UINT32 asynchronous = 0;
    if (encoder_->GetAttributes(&attributes) >= 0 && attributes != nullptr &&
        attributes->GetUINT32(MF_TRANSFORM_ASYNC, &asynchronous) >= 0 && asynchronous != 0) {
      attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, 1);
    }
    (void)encoder_.As(&api_);
    const std::uint32_t bits = setup_.settings.kbps * kBitsPerKilobit;
    set_number(api_.Get(), kAVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
    set_number(api_.Get(), kAVEncCommonMeanBitRate, bits);
    set_number(api_.Get(), kAVEncMPVGOPSize,
               setup_.frames_per_second * std::max<std::uint32_t>(setup_.settings.keyframe_seconds, 1));
    set_number(api_.Get(), kAVEncCommonQualityVsSpeed, setup_.settings.effort);
    set_flag(api_.Get(), kAVLowLatencyMode, setup_.settings.low_latency);

    const ComPtr<IMFMediaType> output = picture_type(MFVideoFormat_H264, setup_);
    const ComPtr<IMFMediaType> input = picture_type(MFVideoFormat_NV12, setup_);
    if (output == nullptr || input == nullptr) {
      return false;
    }
    output->SetUINT32(MF_MT_AVG_BITRATE, bits);
    output->SetUINT32(MF_MT_MPEG2_PROFILE, kHighProfile);
    if (encoder_->SetOutputType(0, output.Get(), 0) < 0 || encoder_->SetInputType(0, input.Get(), 0) < 0) {
      return false;
    }
    if (asynchronous != 0 && encoder_.As(&events_) < 0) {
      return false;
    }
    encoder_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    encoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
  }

  // The picture as Media Foundation carries one, stamped with its time.
  [[nodiscard]] ComPtr<IMFSample> sample_of(std::span<const std::byte> nv12) const {
    ComPtr<IMFMediaBuffer> buffer;
    ComPtr<IMFSample> sample;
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
      // It has settled the details of its output format: accept them and ask again.
      ComPtr<IMFMediaType> settled;
      if (encoder_->GetOutputAvailableType(0, 0, &settled) < 0 ||
          encoder_->SetOutputType(0, settled.Get(), 0) < 0) {
        return Taken::Failed;
      }
      return Taken::Again;
    }
    if (result < 0 || frame == nullptr) {
      return Taken::Failed;
    }
    return read(*frame.Get(), out) ? Taken::Frame : Taken::Failed;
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
    frame.bytes.resize(length);
    std::memcpy(frame.bytes.data(), bytes, length);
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
  std::string problem_;
  std::string name_;
  std::uint64_t fed_ = 0;  // pictures given so far
  unsigned wanted_ = 0;    // pictures the encoder has asked for and not yet been given
  bool hardware_ = false;
  bool drained_ = false;
};

H264Encoder::H264Encoder() : impl_(std::make_unique<Impl>()) {}
H264Encoder::~H264Encoder() = default;

bool H264Encoder::start(const Setup& setup) {
  return impl_->start(setup);
}
const std::string& H264Encoder::problem() const noexcept {
  return impl_->problem();
}
const std::string& H264Encoder::name() const noexcept {
  return impl_->name();
}
bool H264Encoder::hardware() const noexcept {
  return impl_->hardware();
}
bool H264Encoder::encode(std::span<const std::byte> nv12, bool key, std::vector<EncodedFrame>& out) {
  return impl_->encode(nv12, key, out);
}
void H264Encoder::collect(std::vector<EncodedFrame>& out) {
  impl_->collect(out);
}
void H264Encoder::finish(std::vector<EncodedFrame>& out) {
  impl_->finish(out);
}

}  // namespace foc::video
