#include "test_video.h"

#include <Windows.h>

#include <codecapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <objbase.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace foc::tools {
namespace {

using Microsoft::WRL::ComPtr;

// Media Foundation counts time in units of 100 ns.
constexpr std::int64_t kTicksPerSecond = 10'000'000;
constexpr std::uint32_t kBitsPerKilobit = 1000;
constexpr std::uint32_t kKeyframeSeconds = 2;

// Encoder settings, by the identifiers <codecapi.h> gives them (its own names for
// them are macros that do not compile cleanly here).
// CODECAPI_AVEncMPVDefaultBPictureCount
constexpr GUID kSettingBFrames{.Data1 = 0x8d390aac,
                               .Data2 = 0xdc5c,
                               .Data3 = 0x4200,
                               .Data4 = {0xb5, 0x7f, 0x81, 0x4d, 0x04, 0xba, 0xba, 0xb2}};
// CODECAPI_AVEncMPVGOPSize
constexpr GUID kSettingKeyframeInterval{.Data1 = 0x95f31b26,
                                        .Data2 = 0x95a4,
                                        .Data3 = 0x41aa,
                                        .Data4 = {0x93, 0x03, 0x24, 0x6a, 0x7f, 0xc6, 0xee, 0xf1}};

std::string failure(std::string_view step, HRESULT result) {
  return std::format("{} failed (0x{:08X})", step, static_cast<std::uint32_t>(result));
}

// COM and Media Foundation, for as long as the object lives.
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

  [[nodiscard]] HRESULT status() const noexcept { return started_; }

 private:
  HRESULT com_;
  HRESULT started_;
};

std::uint32_t profile_value(H264Profile profile) noexcept {
  switch (profile) {
    case H264Profile::Baseline:
      return eAVEncH264VProfile_Base;
    case H264Profile::Main:
      return eAVEncH264VProfile_Main;
    case H264Profile::High:
      break;
  }
  return eAVEncH264VProfile_High;
}

// The description shared by the encoder's input and output: size, rate, shape.
HRESULT describe_picture(IMFMediaType& type, const GUID& format, const VideoSpec& spec) {
  HRESULT result = type.SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  if (result >= 0) {
    result = type.SetGUID(MF_MT_SUBTYPE, format);
  }
  if (result >= 0) {
    result = type.SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  }
  if (result >= 0) {
    result = MFSetAttributeSize(&type, MF_MT_FRAME_SIZE, spec.width, spec.height);
  }
  if (result >= 0) {
    result = MFSetAttributeRatio(&type, MF_MT_FRAME_RATE, spec.fps, 1);
  }
  if (result >= 0) {
    result = MFSetAttributeRatio(&type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  }
  return result;
}

// One NV12 picture: a full-resolution brightness plane, then one colour pair for
// every 2x2 block of pixels.
void paint(std::span<std::uint8_t> picture, const VideoSpec& spec, std::uint32_t frame) {
  constexpr std::uint32_t kScrollPerFrame = 4;
  constexpr std::uint32_t kBarPerFrame = 8;
  constexpr std::uint32_t kBarWidth = 16;
  constexpr std::uint32_t kByteRange = 256;
  constexpr std::uint8_t kWhite = 235;
  constexpr std::uint32_t kColourFloor = 64;
  constexpr std::uint32_t kColourSpan = 128;
  const std::size_t width = spec.width;
  const std::size_t height = spec.height;
  const std::span<std::uint8_t> brightness = picture.first(width * height);
  const std::span<std::uint8_t> colour = picture.subspan(width * height);
  const std::uint32_t bar = (frame * kBarPerFrame) % spec.width;
  for (std::uint32_t line = 0; line < spec.height; ++line) {
    const std::span<std::uint8_t> row = brightness.subspan(line * width, width);
    for (std::uint32_t column = 0; column < spec.width; ++column) {
      const bool in_bar = column >= bar && column < bar + kBarWidth;
      const std::uint32_t gradient = ((column + line + (frame * kScrollPerFrame)) % kByteRange) / 2;
      row[column] = in_bar ? kWhite : static_cast<std::uint8_t>(gradient);
    }
  }
  for (std::uint32_t line = 0; line < spec.height / 2; ++line) {
    const std::span<std::uint8_t> row = colour.subspan(line * width, width);
    for (std::uint32_t column = 0; column + 1 < spec.width; column += 2) {
      row[column] = static_cast<std::uint8_t>(kColourFloor + ((column * kColourSpan) / spec.width));
      row[column + 1] = static_cast<std::uint8_t>(kColourFloor + ((line * 2 * kColourSpan) / spec.height));
    }
  }
}

HRESULT make_frame(const VideoSpec& spec, std::uint32_t frame, ComPtr<IMFSample>& sample) {
  const DWORD bytes = (spec.width * spec.height * 3) / 2;
  ComPtr<IMFMediaBuffer> buffer;
  HRESULT result = MFCreateMemoryBuffer(bytes, &buffer);
  if (result < 0) {
    return result;
  }
  BYTE* data = nullptr;
  result = buffer->Lock(&data, nullptr, nullptr);
  if (result < 0) {
    return result;
  }
  paint(std::span<std::uint8_t>(data, bytes), spec, frame);
  buffer->Unlock();
  result = buffer->SetCurrentLength(bytes);
  if (result >= 0) {
    result = MFCreateSample(&sample);
  }
  if (result >= 0) {
    result = sample->AddBuffer(buffer.Get());
  }
  if (result >= 0) {
    result = sample->SetSampleTime((static_cast<std::int64_t>(frame) * kTicksPerSecond) / spec.fps);
  }
  if (result >= 0) {
    result = sample->SetSampleDuration(kTicksPerSecond / spec.fps);
  }
  return result;
}

HRESULT open_writer(const VideoSpec& spec, const std::wstring& file, ComPtr<IMFSinkWriter>& writer) {
  ComPtr<IMFAttributes> options;
  HRESULT result = MFCreateAttributes(&options, 3);
  if (result >= 0) {
    result = options->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_FMPEG4);
  }
  if (result >= 0) {
    result = options->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, spec.hardware ? 1U : 0U);
  }
  if (result >= 0) {
    // Encode as fast as the machine can, not at the clip's own pace.
    result = options->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, 1U);
  }
  if (result >= 0) {
    result = MFCreateSinkWriterFromURL(file.c_str(), nullptr, options.Get(), &writer);
  }
  return result;
}

HRESULT add_h264_stream(const VideoSpec& spec, IMFSinkWriter& writer, DWORD& stream) {
  ComPtr<IMFMediaType> encoded;
  HRESULT result = MFCreateMediaType(&encoded);
  if (result >= 0) {
    result = describe_picture(*encoded.Get(), MFVideoFormat_H264, spec);
  }
  if (result >= 0) {
    result = encoded->SetUINT32(MF_MT_AVG_BITRATE, spec.kbps * kBitsPerKilobit);
  }
  if (result >= 0) {
    result = encoded->SetUINT32(MF_MT_MPEG2_PROFILE, profile_value(spec.profile));
  }
  if (result >= 0) {
    result = writer.AddStream(encoded.Get(), &stream);
  }
  return result;
}

HRESULT configure_encoder(const VideoSpec& spec, IMFSinkWriter& writer, DWORD stream) {
  ComPtr<IMFMediaType> raw;
  HRESULT result = MFCreateMediaType(&raw);
  if (result >= 0) {
    result = describe_picture(*raw.Get(), MFVideoFormat_NV12, spec);
  }
  ComPtr<IMFAttributes> encoder;
  if (result >= 0) {
    result = MFCreateAttributes(&encoder, 2);
  }
  if (result >= 0) {
    result = encoder->SetUINT32(kSettingBFrames, spec.b_frames);
  }
  if (result >= 0) {
    result = encoder->SetUINT32(kSettingKeyframeInterval, spec.fps * kKeyframeSeconds);
  }
  if (result >= 0) {
    result = writer.SetInputMediaType(stream, raw.Get(), encoder.Get());
  }
  return result;
}

std::string write_clip(const VideoSpec& spec, const std::wstring& file) {
  ComPtr<IMFSinkWriter> writer;
  HRESULT result = open_writer(spec, file, writer);
  if (result < 0) {
    return failure("creating the MP4 writer", result);
  }
  DWORD stream = 0;
  result = add_h264_stream(spec, *writer.Get(), stream);
  if (result < 0) {
    return failure("describing the H.264 output", result);
  }
  result = configure_encoder(spec, *writer.Get(), stream);
  if (result < 0) {
    return failure("configuring the encoder (it may not support this size, rate or profile)", result);
  }
  result = writer->BeginWriting();
  if (result < 0) {
    return failure("starting the encoder", result);
  }
  const std::uint32_t frames = spec.fps * spec.seconds;
  for (std::uint32_t frame = 0; frame < frames; ++frame) {
    ComPtr<IMFSample> sample;
    result = make_frame(spec, frame, sample);
    if (result >= 0) {
      result = writer->WriteSample(stream, sample.Get());
    }
    if (result < 0) {
      return failure(std::format("encoding frame {}", frame), result);
    }
  }
  result = writer->Finalize();
  return result < 0 ? failure("finishing the file", result) : std::string();
}

// A name for the clip in the user's temporary folder; empty if there is none.
std::wstring temporary_file() {
  std::array<wchar_t, MAX_PATH + 1> folder{};
  const DWORD length = GetTempPathW(static_cast<DWORD>(folder.size()), folder.data());
  if (length == 0 || length >= folder.size()) {
    return {};
  }
  return std::wstring(folder.data(), length) + L"foc-probe-video-" + std::to_wstring(GetCurrentProcessId()) +
         L".mp4";
}

bool read_file(const std::wstring& file, std::vector<std::byte>& bytes) {
  HANDLE handle =  // NOLINT(misc-const-correctness): a const HANDLE is a misplaced const
      CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                  nullptr);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-cstyle-cast,performance-no-int-to-ptr): Windows' own constant
  if (handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  LARGE_INTEGER size{};
  bool complete = GetFileSizeEx(handle, &size) != 0;
  if (complete) {
    bytes.resize(static_cast<std::size_t>(size.QuadPart));
    DWORD got = 0;
    complete = ReadFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr) != 0 &&
               got == bytes.size();
  }
  CloseHandle(handle);
  return complete;
}

}  // namespace

const char* profile_name(H264Profile profile) noexcept {
  switch (profile) {
    case H264Profile::Baseline:
      return "baseline";
    case H264Profile::Main:
      return "main";
    case H264Profile::High:
      break;
  }
  return "high";
}

std::string make_test_video(const VideoSpec& spec, std::vector<std::byte>& clip) {
  if (spec.width == 0 || spec.height == 0 || spec.fps == 0 || spec.width % 2 != 0 || spec.height % 2 != 0) {
    return "width and height must be even and non-zero, and the frame rate non-zero";
  }
  const std::wstring file = temporary_file();
  if (file.empty()) {
    return "no temporary folder";
  }
  std::string error;
  {
    const MediaFoundation media_foundation;
    error = media_foundation.status() < 0 ? failure("starting Media Foundation", media_foundation.status())
                                          : write_clip(spec, file);
  }
  if (error.empty() && !read_file(file, clip)) {
    error = "cannot read the clip back";
  }
  DeleteFileW(file.c_str());
  return error;
}

}  // namespace foc::tools
