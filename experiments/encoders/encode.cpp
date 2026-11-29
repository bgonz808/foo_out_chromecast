// EXPERIMENT - not part of the plugin. Encodes a file of raw NV12 frames with a
// hardware encoder driven directly (not through the sink writer), so that encoder
// properties are set BEFORE the output type, as Microsoft's documentation requires
// for some of them. The same frames can then be encoded with many settings and
// compared fairly.
//
//   foc_encode <frames.nv12> <width> <height> <fps> <out.h264|out.hevc> [key=value ...]
//     codec=h264|hevc  kbps=N  peak=N  rc=cbr|pcvbr|vbr|quality  quality=N  b=N  refs=N
//     qvs=N  lowlatency=0|1  scenario=N  display=N  gop=frames  vendor=8086
#include <windows.h>

#include <codecapi.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>

#include <psapi.h>

#include "core/flac/encoder.h"
#include "core/video/encode/frame_kind.h"
#include "core/video/package/fmp4.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace {

std::map<std::string, std::string> g_options;

bool has(const char* key);
unsigned number(const char* key, unsigned fallback);

// The next frame; at the end of the file, starts over while loops remain.
bool read_frame(FILE* in, std::vector<unsigned char>& frame, size_t bytes) {
  static unsigned remaining = number("loops", 1);
  if (std::fread(frame.data(), 1, bytes, in) == bytes) {
    return true;
  }
  if (remaining > 1) {
    --remaining;
    std::fseek(in, 0, SEEK_SET);
    return std::fread(frame.data(), 1, bytes, in) == bytes;
  }
  return false;
}

// What the encoder itself reports on each output frame: picture type, quantiser,
// keyframe flag. Reading these costs nothing and needs no parser.
struct Audit {
  unsigned typed = 0;
  unsigned idr = 0;
  unsigned i = 0;
  unsigned p = 0;
  unsigned b = 0;
  unsigned clean_points = 0;
  unsigned with_qp = 0;
  unsigned long long qp_sum = 0;
  unsigned qp_low = 1000;
  unsigned qp_high = 0;
  size_t largest = 0;
  size_t second_bytes = 0;
  unsigned second_frames = 0;
  double second_low = 1e12;
  double second_high = 0;
};
Audit g_audit;

// The plugin's own frame-type reader, run on every frame the encoder produces.
std::array<unsigned, 5> g_kinds{};
bool g_hevc_stream = false;
// mp4=<file>: the same frames, packaged by the plugin's own writer (H.264 only).
struct Packager {
  FILE* file = nullptr;
  foc::video::VideoTrack track;
  std::vector<std::byte> data;                      // the frames of the fragment being built
  std::vector<foc::video::FragmentSample> samples;  // and their index
  std::uint32_t sequence = 0;
  std::uint64_t frames = 0;          // packaged so far
  std::uint64_t fragment_start = 0;  // number of the first frame in `data`
  unsigned per_fragment = 60;
  bool started = false;
  unsigned fps = 60;
  // audio=<wav>: 16-bit PCM, encoded block by block with the plugin's FLAC encoder
  // and carried as a second track.
  std::vector<std::byte> pcm;
  std::unique_ptr<foc::FlacEncoder> flac;
  foc::video::AudioTrack audio;
  std::uint64_t audio_frames_done = 0;  // PCM frames already packaged
  std::uint64_t audio_blocks = 0;
  std::size_t frame_bytes = 4;
};
Packager g_packager;

void flush_fragment() {
  constexpr std::uint32_t kUnitsPerFrame = 1000;
  if (g_packager.samples.empty() || !g_packager.started) {
    return;
  }
  // The sound for this stretch of video: every block that starts before the
  // fragment's last frame ends.
  std::vector<std::byte> sound;
  std::vector<foc::video::FragmentSample> blocks;
  const std::uint64_t sound_start = g_packager.audio_frames_done;
  if (g_packager.flac) {
    const std::uint64_t total = g_packager.pcm.size() / g_packager.frame_bytes;
    const std::uint64_t until =
        ((g_packager.fragment_start + g_packager.samples.size()) * g_packager.audio.sample_rate) /
        g_packager.fps;
    while (g_packager.audio_frames_done < until && g_packager.audio_frames_done < total) {
      const std::uint64_t take = (std::min)(static_cast<std::uint64_t>(foc::FlacEncoder::kBlockSize),
                                            total - g_packager.audio_frames_done);
      const std::size_t before = sound.size();
      g_packager.flac->write_pcm(
          std::span<const std::byte>(g_packager.pcm)
              .subspan(static_cast<std::size_t>(g_packager.audio_frames_done) * g_packager.frame_bytes,
                       static_cast<std::size_t>(take) * g_packager.frame_bytes),
          sound);
      if (take < foc::FlacEncoder::kBlockSize) {
        g_packager.flac->finish(sound);  // the last, shorter block
      }
      blocks.push_back(foc::video::FragmentSample{.bytes = static_cast<std::uint32_t>(sound.size() - before),
                                                  .duration = static_cast<std::uint32_t>(take),
                                                  .key = true});
      g_packager.audio_frames_done += take;
      ++g_packager.audio_blocks;
    }
  }
  std::vector<foc::video::TrackRun> runs;
  runs.push_back(foc::video::TrackRun{.track = foc::video::kVideoTrackId,
                                      .decode_time = g_packager.fragment_start * kUnitsPerFrame,
                                      .samples = g_packager.samples,
                                      .data = g_packager.data});
  if (!blocks.empty()) {
    runs.push_back(foc::video::TrackRun{
        .track = foc::video::kAudioTrackId, .decode_time = sound_start, .samples = blocks, .data = sound});
  }
  std::vector<std::byte> out;
  foc::video::fmp4_fragment(out, ++g_packager.sequence, runs);
  std::fwrite(out.data(), 1, out.size(), g_packager.file);
  g_packager.fragment_start = g_packager.frames;
  g_packager.samples.clear();
  g_packager.data.clear();
}

void package_frame(const BYTE* bytes, DWORD length, foc::video::FrameKind kind) {
  constexpr std::uint32_t kUnitsPerFrame = 1000;
  if (g_packager.file == nullptr) {
    return;
  }
  const bool key = kind == foc::video::FrameKind::Key;
  // A fragment ends when it is full, and always before a keyframe, so that every
  // keyframe starts one.
  if (key || g_packager.samples.size() >= g_packager.per_fragment) {
    flush_fragment();
  }
  const std::size_t added = foc::video::frame_for_mp4(
      foc::video::Codec::H264, std::span<const std::byte>(reinterpret_cast<const std::byte*>(bytes), length),
      g_packager.data, &g_packager.track.parameters);
  if (!g_packager.started) {
    if (!key || !g_packager.track.parameters.complete()) {
      g_packager.data.clear();  // nothing can be played before the first keyframe
      return;
    }
    const std::vector<std::byte> init =
        foc::video::fmp4_initialisation(g_packager.track, g_packager.flac ? &g_packager.audio : nullptr);
    std::fwrite(init.data(), 1, init.size(), g_packager.file);
    g_packager.started = true;
  }
  g_packager.samples.push_back(foc::video::FragmentSample{
      .bytes = static_cast<std::uint32_t>(added), .duration = kUnitsPerFrame, .key = key});
  ++g_packager.frames;
}

void tally_kind(const BYTE* bytes, DWORD length) {
  const foc::video::FrameKind kind = foc::video::classify_frame(
      g_hevc_stream ? foc::video::Codec::Hevc : foc::video::Codec::H264,
      std::span<const std::byte>(reinterpret_cast<const std::byte*>(bytes), length));
  ++g_kinds[static_cast<size_t>(kind)];
  package_frame(bytes, length, kind);
}

void audit(IMFSample* sample, DWORD bytes, unsigned fps) {
  UINT32 type = 0;
  if (SUCCEEDED(sample->GetUINT32(MFSampleExtension_VideoEncodePictureType, &type))) {
    ++g_audit.typed;
    if (type == eAVEncH264PictureType_IDR) {
      ++g_audit.idr;
    } else if (type == eAVEncH264PictureType_P) {
      ++g_audit.p;
    } else if (type == eAVEncH264PictureType_B) {
      ++g_audit.b;
    } else {
      ++g_audit.i;
    }
  }
  UINT32 clean = 0;
  if (SUCCEEDED(sample->GetUINT32(MFSampleExtension_CleanPoint, &clean)) && clean != 0) {
    ++g_audit.clean_points;
  }
  UINT64 qp = 0;
  if (SUCCEEDED(sample->GetUINT64(MFSampleExtension_VideoEncodeQP, &qp))) {
    const unsigned luma = static_cast<unsigned>(qp & 0xFFFF);
    ++g_audit.with_qp;
    g_audit.qp_sum += luma;
    g_audit.qp_low = luma < g_audit.qp_low ? luma : g_audit.qp_low;
    g_audit.qp_high = luma > g_audit.qp_high ? luma : g_audit.qp_high;
  }
  g_audit.largest = bytes > g_audit.largest ? bytes : g_audit.largest;
  g_audit.second_bytes += bytes;
  if (++g_audit.second_frames == fps) {
    const double megabits = static_cast<double>(g_audit.second_bytes) * 8.0 / 1e6;
    g_audit.second_low = megabits < g_audit.second_low ? megabits : g_audit.second_low;
    g_audit.second_high = megabits > g_audit.second_high ? megabits : g_audit.second_high;
    g_audit.second_bytes = 0;
    g_audit.second_frames = 0;
  }
}

bool has(const char* key) {
  return g_options.count(key) != 0;
}
unsigned number(const char* key, unsigned fallback) {
  return has(key) ? static_cast<unsigned>(std::atoi(g_options[key].c_str())) : fallback;
}

bool ok(HRESULT result, const char* step) {
  if (FAILED(result)) {
    std::printf("FAILED: %s (0x%08lX)\n", step, static_cast<unsigned long>(result));
    return false;
  }
  return true;
}

IMFTransform* find_encoder(const GUID& subtype, const std::wstring& vendor, bool software, unsigned skip) {
  const MFT_REGISTER_TYPE_INFO output = {MFMediaType_Video, subtype};
  IMFActivate** found = nullptr;
  UINT32 count = 0;
  if (has("adapter") && !software) {
    // Ask for encoders tied to that card specifically.
    IDXGIFactory1* factory = nullptr;
    CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory));
    IDXGIAdapter1* adapter = nullptr;
    IMFAttributes* where = nullptr;
    MFCreateAttributes(&where, 1);
    if (factory != nullptr && SUCCEEDED(factory->EnumAdapters1(number("adapter", 0), &adapter))) {
      DXGI_ADAPTER_DESC1 description = {};
      adapter->GetDesc1(&description);
      where->SetBlob(MFT_ENUM_ADAPTER_LUID, reinterpret_cast<const UINT8*>(&description.AdapterLuid),
                     sizeof(LUID));
    }
    const HRESULT listed =
        MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, nullptr,
                 &output, where, &found, &count);
    std::printf("encoders tied to graphics card %u: %u (0x%08lX)\n", number("adapter", 0), count,
                static_cast<unsigned long>(listed));
  } else {
    MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
              (software ? MFT_ENUM_FLAG_SYNCMFT : MFT_ENUM_FLAG_HARDWARE) | MFT_ENUM_FLAG_SORTANDFILTER,
              nullptr, &output, &found, &count);
  }
  IMFTransform* chosen = nullptr;
  for (UINT32 index = 0; index < count; ++index) {
    wchar_t* id = nullptr;
    UINT32 length = 0;
    found[index]->GetAllocatedString(MFT_ENUM_HARDWARE_VENDOR_ID_Attribute, &id, &length);
    const bool match = software || (id != nullptr && std::wstring(id).find(vendor) != std::wstring::npos);
    CoTaskMemFree(id);
    if (chosen == nullptr && match && skip > 0) {
      --skip;  // index=N: pass over the first N that match
    } else if (chosen == nullptr && match) {
      const HRESULT activated =
          found[index]->ActivateObject(__uuidof(IMFTransform), reinterpret_cast<void**>(&chosen));
      if (FAILED(activated)) {
        std::printf("a matching encoder would not start (0x%08lX)\n", static_cast<unsigned long>(activated));
        chosen = nullptr;
        found[index]->Release();
        continue;
      }
      wchar_t* name = nullptr;
      found[index]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &length);
      std::wprintf(L"encoder: %ls\n", name != nullptr ? name : L"?");
      CoTaskMemFree(name);
    }
    found[index]->Release();
  }
  CoTaskMemFree(found);
  return chosen;
}

IMFMediaType* video_type(const GUID& subtype, UINT32 width, UINT32 height, UINT32 fps) {
  IMFMediaType* type = nullptr;
  MFCreateMediaType(&type);
  type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  type->SetGUID(MF_MT_SUBTYPE, subtype);
  type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  MFSetAttributeSize(type, MF_MT_FRAME_SIZE, width, height);
  MFSetAttributeRatio(type, MF_MT_FRAME_RATE, fps, 1);
  MFSetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  return type;
}

// This process's private memory right now, in MB.
double private_megabytes() {
  PROCESS_MEMORY_COUNTERS_EX counters = {};
  counters.cb = sizeof(counters);
  K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                          sizeof(counters));
  return static_cast<double>(counters.PrivateUsage) / 1048576.0;
}
double g_memory_before = 0;
double g_memory_peak = 0;

int run(int argc, char** argv) {
  g_memory_before = private_megabytes();
  if (argc < 6) {
    std::printf("usage: foc_encode <frames.nv12> <width> <height> <fps> <out> [key=value ...]\n");
    return 2;
  }
  const UINT32 width = static_cast<UINT32>(std::atoi(argv[2]));
  const UINT32 height = static_cast<UINT32>(std::atoi(argv[3]));
  const UINT32 fps = static_cast<UINT32>(std::atoi(argv[4]));
  for (int index = 6; index < argc; ++index) {
    const std::string pair = argv[index];
    const size_t equals = pair.find('=');
    if (equals != std::string::npos) {
      g_options[pair.substr(0, equals)] = pair.substr(equals + 1);
    }
  }
  const bool hevc = has("codec") && g_options["codec"] == "hevc";
  g_hevc_stream = hevc;
  if (has("mp4") && !hevc) {
    g_packager.file = std::fopen(g_options["mp4"].c_str(), "wb");
    g_packager.track.width = width;
    g_packager.track.height = height;
    g_packager.track.timescale = fps * 1000;
    g_packager.per_fragment = number("fragment", fps);
    g_packager.fps = fps;
    if (has("audio")) {
      // A plain 16-bit stereo 44.1 kHz WAV: find its data chunk.
      FILE* wav = std::fopen(g_options["audio"].c_str(), "rb");
      if (wav != nullptr) {
        std::fseek(wav, 0, SEEK_END);
        std::vector<unsigned char> all(static_cast<size_t>(std::ftell(wav)));
        std::fseek(wav, 0, SEEK_SET);
        std::fread(all.data(), 1, all.size(), wav);
        std::fclose(wav);
        for (size_t at = 12; at + 8 <= all.size();) {
          const unsigned length =
              all[at + 4] | (all[at + 5] << 8) | (all[at + 6] << 16) | (all[at + 7] << 24);
          if (std::memcmp(&all[at], "data", 4) == 0) {
            const size_t bytes = (std::min)(static_cast<size_t>(length), all.size() - at - 8) & ~size_t{3};
            g_packager.pcm.resize(bytes);
            std::memcpy(g_packager.pcm.data(), &all[at + 8], bytes);
            break;
          }
          at += 8 + length + (length & 1);
        }
      }
      g_packager.audio.sample_rate = 44100;
      g_packager.audio.channels = 2;
      g_packager.audio.bits_per_sample = 16;
      g_packager.flac = std::make_unique<foc::FlacEncoder>(
          foc::FlacEncoder::Format{.sample_rate = 44100, .channels = 2, .bits_per_sample = 16});
      g_packager.audio.stream_info = foc::video::flac_stream_info(g_packager.flac->stream_header());
      std::printf("audio: %zu bytes of PCM, stream description %zu bytes\n", g_packager.pcm.size(),
                  g_packager.audio.stream_info.size());
    }
  }
  const std::string vendor = has("vendor") ? g_options["vendor"] : "8086";
  const bool software = number("sw", 0) != 0;
  IMFTransform* encoder =
      find_encoder(hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264, std::wstring(vendor.begin(), vendor.end()),
                   software, number("index", 0));
  if (encoder == nullptr) {
    std::printf("FAILED: no hardware encoder from vendor %s\n", vendor.c_str());
    return 1;
  }
  IMFAttributes* attributes = nullptr;
  encoder->GetAttributes(&attributes);
  if (!software) {
    attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, 1);
  }

  // adapter=N: a Direct3D 11 device on that graphics card, handed to the encoder. Some
  // hardware encoders will not start, or choose a different internal path, without one.
  if (has("adapter")) {
    IDXGIFactory1* factory = nullptr;
    CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory));
    IDXGIAdapter1* adapter = nullptr;
    if (factory != nullptr && SUCCEEDED(factory->EnumAdapters1(number("adapter", 0), &adapter))) {
      DXGI_ADAPTER_DESC1 description = {};
      adapter->GetDesc1(&description);
      std::wprintf(L"graphics device for the encoder: %ls\n", description.Description);
      ID3D11Device* device = nullptr;
      ID3D11DeviceContext* context = nullptr;
      const HRESULT made =
          D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                            D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                            D3D11_SDK_VERSION, &device, nullptr, &context);
      if (ok(made, "creating the graphics device")) {
        ID3D11Multithread* shared = nullptr;
        device->QueryInterface(__uuidof(ID3D11Multithread), reinterpret_cast<void**>(&shared));
        if (shared != nullptr) {
          shared->SetMultithreadProtected(TRUE);
        }
        IMFDXGIDeviceManager* manager = nullptr;
        UINT token = 0;
        MFCreateDXGIDeviceManager(&token, &manager);
        manager->ResetDevice(device, token);
        ok(encoder->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(manager)),
           "handing the device to the encoder");
      }
    }
  }

  // ---- properties first, before any type is set
  ICodecAPI* api = nullptr;
  encoder->QueryInterface(__uuidof(ICodecAPI), reinterpret_cast<void**>(&api));
  const auto set = [api](const GUID& what, const char* label, unsigned value) {
    VARIANT wanted;
    VariantInit(&wanted);
    wanted.vt = VT_UI4;
    wanted.ulVal = value;
    std::printf("  set %-22s = %-8u -> 0x%08lX\n", label, value,
                static_cast<unsigned long>(api->SetValue(&what, &wanted)));
  };
  const auto set_flag = [api](const GUID& what, const char* label, bool value) {
    VARIANT wanted;
    VariantInit(&wanted);
    wanted.vt = VT_BOOL;
    wanted.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    std::printf("  set %-22s = %-8s -> 0x%08lX\n", label, value ? "on" : "off",
                static_cast<unsigned long>(api->SetValue(&what, &wanted)));
  };
  const unsigned kbps = number("kbps", 5000);
  if (has("rc")) {
    const std::string mode = g_options["rc"];
    set(CODECAPI_AVEncCommonRateControlMode, "rate control mode",
        mode == "pcvbr"     ? eAVEncCommonRateControlMode_PeakConstrainedVBR
        : mode == "vbr"     ? eAVEncCommonRateControlMode_UnconstrainedVBR
        : mode == "quality" ? eAVEncCommonRateControlMode_Quality
                            : eAVEncCommonRateControlMode_CBR);
  }
  set(CODECAPI_AVEncCommonMeanBitRate, "mean bitrate", kbps * 1000);
  if (has("peak")) {
    set(CODECAPI_AVEncCommonMaxBitRate, "peak bitrate", number("peak", kbps * 2) * 1000);
  }
  if (has("quality")) {
    set(CODECAPI_AVEncCommonQuality, "quality", number("quality", 70));
  }
  set(CODECAPI_AVEncMPVGOPSize, "keyframe interval", number("gop", fps * 2));
  if (has("b")) {
    set(CODECAPI_AVEncMPVDefaultBPictureCount, "B-frames", number("b", 0));
  }
  if (has("refs")) {
    set(CODECAPI_AVEncVideoMaxNumRefFrame, "max reference frames", number("refs", 1));
  }
  if (has("lowlatency")) {
    set_flag(CODECAPI_AVLowLatencyMode, "low-latency mode", number("lowlatency", 0) != 0);
  }
  if (has("qvs")) {
    set(CODECAPI_AVEncCommonQualityVsSpeed, "quality vs speed", number("qvs", 50));
  }
  if (has("scenario")) {
    set(CODECAPI_AVScenarioInfo, "scenario", number("scenario", 0));
  }
  if (has("display")) {
    set(CODECAPI_VideoEncoderDisplayContentType, "display content type", number("display", 0));
  }

  // ---- then the types: output before input
  IMFMediaType* output = video_type(hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264, width, height, fps);
  output->SetUINT32(MF_MT_AVG_BITRATE, kbps * 1000);
  if (hevc) {
    output->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH265VProfile_Main_420_8);
    output->SetUINT32(MF_MT_MPEG2_LEVEL, number("level", eAVEncH265VLevel4_1));
  } else {
    output->SetUINT32(MF_MT_MPEG2_PROFILE, has("profile") && g_options["profile"] == "main"
                                               ? eAVEncH264VProfile_Main
                                               : eAVEncH264VProfile_High);
    if (has("level")) {
      output->SetUINT32(MF_MT_MPEG2_LEVEL, number("level", 51));
    }
  }
  if (!ok(encoder->SetOutputType(0, output, 0), "output type")) {
    return 1;
  }
  IMFMediaType* input = video_type(MFVideoFormat_NV12, width, height, fps);
  if (!ok(encoder->SetInputType(0, input, 0), "input type")) {
    return 1;
  }
  const auto report = [api](const GUID& what, const char* label) {
    VARIANT got;
    VariantInit(&got);
    if (SUCCEEDED(api->GetValue(&what, &got))) {
      std::printf("  encoder reports %-22s = %lu\n", label,
                  got.vt == VT_BOOL ? (got.boolVal != 0 ? 1UL : 0UL) : got.ulVal);
    }
  };
  report(CODECAPI_AVEncCommonRateControlMode, "rate control mode");
  report(CODECAPI_AVEncMPVDefaultBPictureCount, "B-frames");
  report(CODECAPI_AVEncVideoMaxNumRefFrame, "max reference frames");
  report(CODECAPI_AVLowLatencyMode, "low-latency mode");

  IMFMediaEventGenerator* events = nullptr;
  if (!software &&
      !ok(encoder->QueryInterface(__uuidof(IMFMediaEventGenerator), reinterpret_cast<void**>(&events)),
          "event source")) {
    return 1;
  }
  encoder->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
  encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
  encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

  FILE* in = std::fopen(argv[1], "rb");
  FILE* out = std::fopen(argv[5], "wb");
  if (in == nullptr || out == nullptr) {
    std::printf("FAILED: cannot open the files\n");
    return 1;
  }
  const size_t frame_bytes = static_cast<size_t>(width) * height * 3 / 2;
  std::vector<unsigned char> frame(frame_bytes);
  const LONGLONG ticks = 10'000'000;
  unsigned fed = 0;
  unsigned produced = 0;
  size_t written = 0;
  bool draining = false;
  const auto started = std::chrono::steady_clock::now();
  // A software encoder is driven by plain calls: give it frames until it will take
  // no more, take what it has produced, repeat; then drain.
  const auto take_output = [&]() -> bool {
    MFT_OUTPUT_STREAM_INFO info = {};
    encoder->GetOutputStreamInfo(0, &info);
    MFT_OUTPUT_DATA_BUFFER data = {};
    if ((info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) == 0) {
      IMFMediaBuffer* room = nullptr;
      MFCreateMemoryBuffer(info.cbSize != 0 ? info.cbSize : width * height * 2, &room);
      MFCreateSample(&data.pSample);
      data.pSample->AddBuffer(room);
      room->Release();
    }
    DWORD status = 0;
    const HRESULT result = encoder->ProcessOutput(0, 1, &data, &status);
    bool got = false;
    if (SUCCEEDED(result) && data.pSample != nullptr) {
      IMFMediaBuffer* whole = nullptr;
      if (SUCCEEDED(data.pSample->ConvertToContiguousBuffer(&whole))) {
        BYTE* bytes = nullptr;
        DWORD length = 0;
        whole->Lock(&bytes, nullptr, &length);
        written += std::fwrite(bytes, 1, length, out);
        audit(data.pSample, length, fps);
        tally_kind(bytes, length);
        whole->Unlock();
        whole->Release();
      }
      ++produced;
      got = true;
    } else if (result == MF_E_TRANSFORM_STREAM_CHANGE) {
      IMFMediaType* changed = nullptr;
      if (SUCCEEDED(encoder->GetOutputAvailableType(0, 0, &changed))) {
        encoder->SetOutputType(0, changed, 0);
        changed->Release();
      }
      got = true;
    }
    if (data.pSample != nullptr) {
      data.pSample->Release();
    }
    if (data.pEvents != nullptr) {
      data.pEvents->Release();
    }
    return got;
  };
  if (software) {
    while (read_frame(in, frame, frame_bytes)) {
      if (has("cut") && fed >= number("cut", 0)) {
        for (size_t index = 0; index < static_cast<size_t>(width) * height; ++index) {
          frame[index] = static_cast<unsigned char>(255 - frame[index]);  // a hard cut: the picture inverted
        }
      }
      if (has("force") && fed == number("force", 0)) {
        VARIANT now;
        VariantInit(&now);
        now.vt = VT_UI4;
        now.ulVal = 1;
        std::printf("  frame %u: keyframe requested -> 0x%08lX\n", fed,
                    static_cast<unsigned long>(api->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &now)));
      }
      IMFMediaBuffer* buffer = nullptr;
      MFCreateMemoryBuffer(static_cast<DWORD>(frame_bytes), &buffer);
      BYTE* bytes = nullptr;
      buffer->Lock(&bytes, nullptr, nullptr);
      std::memcpy(bytes, frame.data(), frame_bytes);
      buffer->Unlock();
      buffer->SetCurrentLength(static_cast<DWORD>(frame_bytes));
      IMFSample* sample = nullptr;
      MFCreateSample(&sample);
      sample->AddBuffer(buffer);
      sample->SetSampleTime(static_cast<LONGLONG>(fed) * ticks / fps);
      sample->SetSampleDuration(ticks / fps);
      HRESULT given = encoder->ProcessInput(0, sample, 0);
      while (given == MF_E_NOTACCEPTING) {
        if (!take_output()) {
          break;
        }
        given = encoder->ProcessInput(0, sample, 0);
      }
      ok(given, "giving the software encoder a frame");
      sample->Release();
      buffer->Release();
      ++fed;
      while (take_output()) {
      }
    }
    encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    encoder->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    while (take_output()) {
    }
  }
  for (bool finished = software; !finished;) {
    IMFMediaEvent* event = nullptr;
    if (!ok(events->GetEvent(0, &event), "waiting for the encoder")) {
      break;
    }
    MediaEventType type = MEUnknown;
    event->GetType(&type);
    event->Release();
    if (type == METransformNeedInput) {
      if (draining) {
        continue;
      }
      if (read_frame(in, frame, frame_bytes)) {
        if (has("cut") && fed >= number("cut", 0)) {
          for (size_t index = 0; index < static_cast<size_t>(width) * height; ++index) {
            frame[index] =
                static_cast<unsigned char>(255 - frame[index]);  // a hard cut: the picture inverted
          }
        }
        if (has("force") && fed == number("force", 0)) {
          VARIANT now;
          VariantInit(&now);
          now.vt = VT_UI4;
          now.ulVal = 1;
          std::printf("  frame %u: keyframe requested -> 0x%08lX\n", fed,
                      static_cast<unsigned long>(api->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &now)));
        }
        IMFMediaBuffer* buffer = nullptr;
        MFCreateMemoryBuffer(static_cast<DWORD>(frame_bytes), &buffer);
        BYTE* bytes = nullptr;
        buffer->Lock(&bytes, nullptr, nullptr);
        std::memcpy(bytes, frame.data(), frame_bytes);
        buffer->Unlock();
        buffer->SetCurrentLength(static_cast<DWORD>(frame_bytes));
        IMFSample* sample = nullptr;
        MFCreateSample(&sample);
        sample->AddBuffer(buffer);
        sample->SetSampleTime(static_cast<LONGLONG>(fed) * ticks / fps);
        sample->SetSampleDuration(ticks / fps);
        ok(encoder->ProcessInput(0, sample, 0), "giving the encoder a frame");
        sample->Release();
        buffer->Release();
        ++fed;
        if (fed % 30 == 0) {
          g_memory_peak = (std::max)(g_memory_peak, private_megabytes());
        }
      } else {
        draining = true;
        encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        encoder->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
      }
    } else if (type == METransformHaveOutput) {
      MFT_OUTPUT_STREAM_INFO info = {};
      encoder->GetOutputStreamInfo(0, &info);
      MFT_OUTPUT_DATA_BUFFER data = {};
      if ((info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) ==
          0) {
        IMFMediaBuffer* room = nullptr;
        MFCreateMemoryBuffer(info.cbSize, &room);
        MFCreateSample(&data.pSample);
        data.pSample->AddBuffer(room);
        room->Release();
      }
      DWORD status = 0;
      const HRESULT result = encoder->ProcessOutput(0, 1, &data, &status);
      if (result == MF_E_TRANSFORM_STREAM_CHANGE) {
        IMFMediaType* changed = nullptr;
        if (SUCCEEDED(encoder->GetOutputAvailableType(0, 0, &changed))) {
          encoder->SetOutputType(0, changed, 0);
          changed->Release();
        }
      } else if (SUCCEEDED(result) && data.pSample != nullptr) {
        IMFMediaBuffer* whole = nullptr;
        if (SUCCEEDED(data.pSample->ConvertToContiguousBuffer(&whole))) {
          BYTE* bytes = nullptr;
          DWORD length = 0;
          whole->Lock(&bytes, nullptr, &length);
          written += std::fwrite(bytes, 1, length, out);
          audit(data.pSample, length, fps);
          tally_kind(bytes, length);
          whole->Unlock();
          whole->Release();
        }
        ++produced;
      } else if (FAILED(result)) {
        ok(result, "taking output from the encoder");
      }
      if (data.pSample != nullptr) {
        data.pSample->Release();
      }
      if (data.pEvents != nullptr) {
        data.pEvents->Release();
      }
    } else if (type == METransformDrainComplete) {
      finished = true;
    }
  }
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  std::fclose(in);
  std::fclose(out);
  if (g_packager.file != nullptr) {
    flush_fragment();
    std::fclose(g_packager.file);
    std::printf("PACKAGED audio: %llu blocks, %llu samples\n",
                static_cast<unsigned long long>(g_packager.audio_blocks),
                static_cast<unsigned long long>(g_packager.audio_frames_done));
    std::printf("PACKAGED %llu frames in %u fragments\n", static_cast<unsigned long long>(g_packager.frames),
                g_packager.sequence);
  }
  std::printf(
      "AUDIT (from the encoder's own sample attributes): picture type on %u of %u frames: %u IDR, %u I, %u "
      "P, %u B; "
      "keyframe flag on %u\n",
      g_audit.typed, produced, g_audit.idr, g_audit.i, g_audit.p, g_audit.b, g_audit.clean_points);
  std::printf("PLUGIN frame reader: %u key, %u I, %u P, %u B, %u unknown\n", g_kinds[1], g_kinds[2],
              g_kinds[3], g_kinds[4], g_kinds[0]);
  if (g_audit.with_qp > 0) {
    std::printf("AUDIT quantiser on %u frames: mean %.1f, range %u to %u\n", g_audit.with_qp,
                static_cast<double>(g_audit.qp_sum) / g_audit.with_qp, g_audit.qp_low, g_audit.qp_high);
  } else {
    std::printf("AUDIT quantiser: not reported\n");
  }
  std::printf("AUDIT bitrate: largest frame %zu bytes; per-second %.2f to %.2f Mbit/s\n", g_audit.largest,
              g_audit.second_low, g_audit.second_high);
  g_memory_peak = (std::max)(g_memory_peak, private_megabytes());
  std::printf(
      "MEMORY before the encoder %.0f MB, peak while encoding %.0f MB, so the encoder and its frames took "
      "%.0f MB\n",
      g_memory_before, g_memory_peak, g_memory_peak - g_memory_before);
  std::printf("RESULT frames_in=%u frames_out=%u bytes=%zu kbps=%.0f encode_fps=%.0f\n", fed, produced,
              written,
              fed > 0 ? static_cast<double>(written) * 8.0 / (static_cast<double>(fed) / fps) / 1000.0 : 0.0,
              seconds > 0 ? fed / seconds : 0.0);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  MFStartup(MF_VERSION);
  const int result = run(argc, argv);
  MFShutdown();
  CoUninitialize();
  return result;
}
