// encoder_probe: which hardware encoders start in this process, on which card, and how long
// each try takes - built twice: as any program is, and marked for the discrete card (the
// export NVIDIA's and AMD's drivers read from a program's file, FOC_PREFER_DISCRETE). On a
// laptop with two cards NVIDIA's encoder is listed but refused to start in foobar2000
// (0x8000FFFF, ~400 ms, 2026-12-04): is it the card the process runs on?
//
//     encoder_probe [width height]
//     encoder_probe churn ROUNDS [VEN_xxxx] [alternate|finish|abrupt]
//     encoder_probe speed [VEN_xxxx] [hevc|h264] [width height] [pictures a phase] [key|fresh]
//     encoder_probe depth [WIDTH HEIGHT] [kbps] [pictures a round] [rounds] [VEN_xxxx]
//     encoder_probe reports [VEN_xxxx]
//     encoder_probe bench FILE.nv12 WIDTH HEIGHT [hevc|h264] [pictures a setting] [VEN_xxxx] [rate] [effort
//     quality]
//                         [frame QP]  (each picture given its own quantiser, as the rate guard does over the
//                         ceiling) [rt]        (the pictures as render targets, as the pipeline's conversion
//                         makes them)
//     encoder_probe paced FILE.nv12 WIDTH HEIGHT [hevc|h264] [kbps] [effort] [seconds] [rate] [VEN_xxxx]
// paced: a clip's frames (raw NV12, as `bench` takes them, up to 60) given to one encoder at a cast's
// pace - a picture every 1/rate s - at a constant bitrate and one effort (0 Faster, 50 Balanced, 100
// Better), from a ring on its card: the encoder alone, nothing drawn or converted, for its share of the
// card's power beside a recorder of the card's watts. A CSV line a second: pictures given, the median and
// longest encode call, kbit out, pictures given late.
// depth: HEVC Main against Main10 (an 8b->10b step as the last on the card): pictures drawn as a
// visualizer draws them (8-bit, dark slow gradients with moving grain, fixed seeds), converted on the
// encoder's card by the pipeline's converter (gpu_nv12.h) to NV12 or P010 - the conversion timed - and
// kept there, then given to a fresh encoder at a constant bitrate as fast as it takes them, the depths
// alternating round by round. A CSV line a round: pictures a second, size, and the bits the stream's
// sequence set says.
// reports: what the vendor's hardware HEVC encoder says it can report of its own work (Windows' codec
// properties: each frame's PSNR against its own input, maps of quantisers, bits and SATD by block) -
// supported, and settable. Only that vendor's encoder is started (another card's could wake it).
// bench: a clip's frames (raw NV12, each one different - ffmpeg's mpdecimate) through a fresh
// encoder for each effort value (Media Foundation's 0-100: does the encoder tell them all
// apart?) at each quality, given as fast as it takes them from a ring on its card - the
// visualizer out of the loop, so every run is the same. A CSV line a setting.
// speed: whether an encoder heeds "quality vs speed" changed while it runs (no restart) -
// the pictures a second it takes in each phase (Better, Faster, Balanced, Better, Faster).
// churn: the vendor's encoder started, given a few pictures and let go - ROUNDS times, every
// other round finished first (drained), the rest let go at once - for teardown races in a
// vendor's encoder (NVIDIA's crashed foobar2000 after a picture ended, 2026-12-05). Exit 0
// if every round came back; a crash ends the process (no crash dialog: see main).
#include <Windows.h>

#include <d3d11.h>
#include <icodecapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <objbase.h>
#include <timeapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "core/net.h"
#include "core/video/codec.h"
#include "core/video/encode/media_foundation.h"
#include "core/video/encode/nv12.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/gpu/gpu_nv12.h"
#include "core/video/package/fmp4.h"

#ifdef FOC_PREFER_DISCRETE
// NOLINTBEGIN: names and linkage the drivers look for
extern "C" {
extern __declspec(dllexport) DWORD NvOptimusEnablement;
extern __declspec(dllexport) int AmdPowerXpressRequestHighPerformance;
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
// NOLINTEND
#endif

namespace {

using foc::video::Codec;
using foc::video::VideoEncoder;

constexpr std::uint32_t kFramesPerSecond = 60;
constexpr std::uint32_t kKbps = 8000;

void try_vendor(Codec codec, std::string_view vendor, std::uint32_t width, std::uint32_t height) {
  VideoEncoder encoder;
  VideoEncoder::Setup setup;
  setup.width = width;
  setup.height = height;
  setup.frames_per_second = kFramesPerSecond;
  setup.codec = codec;
  setup.on_gpu = true;
  setup.prefer_vendor = std::string(vendor);
  setup.settings.kbps = kKbps;
  setup.settings.keyframe_seconds = 2;
  const auto started = std::chrono::steady_clock::now();
  const bool ok = encoder.start(setup);
  const auto took =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)
          .count();
  std::cout << (codec == Codec::H264 ? "H.264" : "HEVC ") << "  prefer " << vendor << ": ";
  if (ok) {
    std::cout << encoder.name() << (encoder.hardware() ? " (hardware" : " (software")
              << (encoder.gpu() ? ", textures)" : ", memory)") << " in " << took << " ms\n";
  } else {
    std::cout << "none started in " << took << " ms: " << encoder.problem() << '\n';
  }
  for (const std::string& other : encoder.passed_over()) {
    std::cout << "        passed over: " << other << '\n';
  }
}

// The churn (see the top). Says every 25 rounds how far it got.
int churn(std::uint32_t rounds, std::string_view vendor, std::string_view mode) {
  constexpr std::uint32_t kWidth = 1920;
  constexpr std::uint32_t kHeight = 1080;
  constexpr std::uint32_t kPictures = 8;
  constexpr std::uint32_t kTellEvery = 25;
  constexpr std::byte kGrey{0x80};
  std::vector<std::byte> picture(foc::video::nv12_bytes(kWidth, kHeight), kGrey);
  std::vector<foc::video::EncodedFrame> frames;
  std::string name;
  for (std::uint32_t round = 0; round < rounds; ++round) {
    VideoEncoder encoder;
    VideoEncoder::Setup setup;
    setup.width = kWidth;
    setup.height = kHeight;
    setup.frames_per_second = kFramesPerSecond;
    setup.on_gpu = true;
    setup.prefer_vendor = std::string(vendor);
    setup.settings.kbps = kKbps;
    setup.settings.keyframe_seconds = 2;
    setup.settings.low_latency = true;
    if (!encoder.start(setup)) {
      std::cout << "round " << round << ": no encoder (" << encoder.problem() << ")\n";
      return 1;
    }
    name = encoder.name();
    frames.clear();
    for (std::uint32_t number = 0; number < kPictures; ++number) {
      if (!encoder.encode(picture, number == 0, frames)) {
        std::cout << "round " << round << ": " << encoder.problem() << '\n';
        break;
      }
    }
    if (mode == "finish" || (mode != "abrupt" && round % 2 == 0)) {
      encoder.finish(frames);
    }
    if ((round + 1) % kTellEvery == 0) {
      std::cout << "  " << (round + 1) << " rounds (" << name << ")\n" << std::flush;
    }
  }
  std::cout << "churn done: " << rounds << " rounds of " << name << '\n';
  return 0;
}

// The speed (see the top): one encoder, pictures given as fast as it takes them, its
// "quality vs speed" changed between phases without a restart. A picture that moves (a
// textured band scrolled sideways, as a spectrogram does) so that every frame is work.

// A band twice as wide as the picture, a little noise on a wave: each picture is a
// window into it.
std::vector<std::uint8_t> make_band(std::uint32_t width, std::uint32_t height) {
  constexpr std::uint32_t kSeed = 12345;
  constexpr std::uint32_t kMultiplier = 1103515245U;  // (a linear congruential generator)
  constexpr std::uint32_t kIncrement = 12345U;
  constexpr std::uint32_t kNoise = 15U;
  constexpr std::uint32_t kFloor = 32;
  constexpr std::uint32_t kAcross = 7;
  constexpr std::uint32_t kDown = 3;
  constexpr std::uint32_t kWave = 255U;
  constexpr std::uint32_t kTopBits = 24U;
  const std::size_t wide = std::size_t{width} * 2;
  std::vector<std::uint8_t> band(wide * height);
  std::uint32_t seed = kSeed;
  for (std::size_t row = 0; row < height; ++row) {
    for (std::size_t column = 0; column < wide; ++column) {
      seed = (seed * kMultiplier) + kIncrement;
      const auto wave = static_cast<std::uint32_t>(((column * kAcross) + (row * kDown)) & kWave);
      band[(row * wide) + column] =
          static_cast<std::uint8_t>((wave / 2) + kFloor + ((seed >> kTopBits) & kNoise));
    }
  }
  return band;
}

void say_retune(const VideoEncoder& encoder, std::uint32_t effort, bool taken) {
  std::cout << "  -> effort " << effort << (taken ? " taken" : " REFUSED");
  for (const foc::video::SettingNote& note : encoder.settings_taken()) {
    std::cout << " [" << note.name << ' ' << note.wanted << (note.accepted ? " ok" : " no");
    if (note.now) {
      std::cout << ", now " << *note.now;
    }
    std::cout << ']';
  }
  std::cout << '\n';
}

struct Phase {
  double pictures_a_second = 0.0;
  std::uint64_t bytes_a_frame = 0;
  bool failed = false;
};

constexpr std::uint32_t kStep = 13;  // pixels the picture moves a frame

// The band's window at `offset`, as NV12 (grey colour).
void window_of(const std::vector<std::uint8_t>& band, std::uint32_t width, std::uint32_t height,
               std::size_t offset, std::vector<std::byte>& picture) {
  const std::size_t wide = std::size_t{width} * 2;
  for (std::size_t row = 0; row < height; ++row) {
    std::memcpy(&picture[row * width], &band[(row * wide) + offset], width);
  }
}

// A ring of pictures on the encoder's card, made once: a phase then measures the encoder
// alone, not the upload of each picture from memory. None if the encoder takes memory.
std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> make_textures(const VideoEncoder& encoder,
                                                                   const std::vector<std::uint8_t>& band,
                                                                   std::uint32_t width,
                                                                   std::uint32_t height) {
  constexpr std::size_t kRing = 24;
  std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> textures;
  ID3D11Device* device = encoder.device();
  if (!encoder.gpu() || device == nullptr) {
    return textures;
  }
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
  device->GetImmediateContext(context.GetAddressOf());
  std::vector<std::byte> picture(foc::video::nv12_bytes(width, height), std::byte{0x80});
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_NV12;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  for (std::size_t index = 0; index < kRing; ++index) {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    if (device->CreateTexture2D(&description, nullptr, texture.GetAddressOf()) < 0) {
      return {};
    }
    window_of(band, width, height, (index * kStep) % width, picture);
    context->UpdateSubresource(texture.Get(), 0, nullptr, picture.data(), width, 0);
    textures.push_back(texture);
  }
  context->Flush();
  return textures;
}

// `frames` pictures, each the band's window moved on (from the ring on the card, if there
// is one); `given` counts across phases. `key_first`: a keyframe asked for at the start.
Phase encode_phase(VideoEncoder& encoder, const std::vector<std::uint8_t>& band,
                   const std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>>& textures, std::uint32_t width,
                   std::uint32_t height, std::uint32_t frames, bool key_first, std::uint64_t& given) {
  constexpr double kMicrosPerSecond = 1e6;
  std::vector<std::byte> picture(foc::video::nv12_bytes(width, height), std::byte{0x80});
  std::vector<foc::video::EncodedFrame> out;
  std::uint64_t bytes = 0;
  std::uint64_t came = 0;
  const auto began = std::chrono::steady_clock::now();
  for (std::uint32_t number = 0; number < frames; ++number, ++given) {
    const bool key = given == 0 || (key_first && number == 0);
    out.clear();
    bool encoded = false;
    if (!textures.empty()) {
      encoded = encoder.encode(*textures[given % textures.size()].Get(), key, out);
    } else {
      window_of(band, width, height, (given * kStep) % width, picture);
      encoded = encoder.encode(picture, key, out);
    }
    if (!encoded) {
      std::cout << "failed: " << encoder.problem() << '\n';
      return Phase{.failed = true};
    }
    for (const foc::video::EncodedFrame& frame : out) {
      bytes += frame.bytes.size();
      ++came;
    }
  }
  const auto micros =
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - began).count();
  return Phase{
      .pictures_a_second = static_cast<double>(frames) * kMicrosPerSecond / static_cast<double>(micros),
      .bytes_a_frame = came == 0 ? 0 : bytes / came};
}

VideoEncoder::Setup speed_setup(std::string_view vendor, Codec codec, std::uint32_t width,
                                std::uint32_t height, std::uint32_t effort) {
  constexpr std::uint32_t kQuality = 80;
  constexpr std::uint32_t kUserKbps = 25000;
  constexpr std::uint32_t kReferences = 4;
  constexpr std::uint32_t kKeyframeSeconds = 8;
  VideoEncoder::Setup setup;
  setup.width = width;
  setup.height = height;
  setup.frames_per_second = kFramesPerSecond;
  setup.codec = codec;
  setup.on_gpu = true;
  setup.prefer_vendor = std::string(vendor);
  setup.settings.rate_control = foc::video::RateControl::Quality;
  setup.settings.quality = kQuality;
  setup.settings.kbps = kUserKbps;
  setup.settings.effort = effort;
  setup.settings.keyframe_seconds = kKeyframeSeconds;
  setup.settings.references = kReferences;
  setup.settings.low_latency = true;
  return setup;
}

void say_speed_start(const VideoEncoder& encoder, const VideoEncoder::Setup& setup, std::uint32_t frames,
                     bool on_card, std::string_view way) {
  std::cout << encoder.name() << (encoder.gpu() ? " (textures)" : " (memory)") << ", " << setup.width << 'x'
            << setup.height << ' ' << foc::video::codec_name(setup.codec) << ", " << frames
            << " pictures a phase; "
            << (on_card ? "pictures from a ring on the card" : "pictures from memory")
            << (way == "fresh" ? "; a new encoder each phase" : "")
            << (way == "key" ? "; a keyframe each phase" : "") << '\n';
}

// `way`: "" (one encoder, its speed changed between phases), "key" (the same, a keyframe
// at each phase's start) or "fresh" (a new encoder for each phase: the baseline).
int speed(std::string_view vendor, Codec codec, std::uint32_t width, std::uint32_t height,
          std::uint32_t frames, std::string_view way) {
  constexpr std::uint32_t kKilobyte = 1024;
  constexpr std::array<std::uint32_t, 5> kEfforts{100, 0, 50, 100, 0};
  const bool fresh = way == "fresh";
  const std::vector<std::uint8_t> band = make_band(width, height);
  std::unique_ptr<VideoEncoder> encoder;
  std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> textures;
  VideoEncoder::Setup setup = speed_setup(vendor, codec, width, height, kEfforts.front());
  std::uint64_t given = 0;
  for (std::size_t phase = 0; phase < kEfforts.size(); ++phase) {
    setup.settings.effort = kEfforts.at(phase);
    if (encoder == nullptr || fresh) {
      textures.clear();
      encoder.reset();
      encoder = std::make_unique<VideoEncoder>();
      if (!encoder->start(setup)) {
        std::cout << "no encoder: " << encoder->problem() << '\n';
        return 1;
      }
      textures = make_textures(*encoder, band, width, height);
      given = 0;
      if (phase == 0) {
        say_speed_start(*encoder, setup, frames, !textures.empty(), way);
      }
    } else {
      say_retune(*encoder, setup.settings.effort, encoder->retune(setup.settings));
    }
    const Phase done = encode_phase(*encoder, band, textures, width, height, frames, way == "key", given);
    if (done.failed) {
      return 1;
    }
    std::cout << "effort " << kEfforts.at(phase) << ": " << static_cast<int>(done.pictures_a_second)
              << " pictures a second, " << done.bytes_a_frame / kKilobyte << " KB a frame\n"
              << std::flush;
  }
  return 0;
}

// ---- The bench (see the top).

// Up to `most` frames of `bytes` each from `file`; how many in `count`.
std::vector<std::byte> read_frames(const std::filesystem::path& file, std::size_t bytes, std::size_t most,
                                   std::size_t& count) {
  std::ifstream in(file, std::ios::binary);
  in.seekg(0, std::ios::end);
  const std::streamoff size = in ? static_cast<std::streamoff>(in.tellg()) : 0;
  in.seekg(0);
  count = size <= 0 || bytes == 0 ? 0 : std::min<std::size_t>(static_cast<std::size_t>(size) / bytes, most);
  std::vector<std::byte> frames(count * bytes);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  in.read(reinterpret_cast<char*>(frames.data()), static_cast<std::streamsize>(frames.size()));
  if (!in) {
    count = 0;
    frames.clear();
  }
  return frames;
}

// The frames on the encoder's card, one texture each.
std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> frames_on_card(const VideoEncoder& encoder,
                                                                    const std::vector<std::byte>& frames,
                                                                    std::size_t count, std::uint32_t width,
                                                                    std::uint32_t height,
                                                                    bool render_targets) {
  std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> textures;
  ID3D11Device* device = encoder.device();
  if (!encoder.gpu() || device == nullptr) {
    return textures;
  }
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
  device->GetImmediateContext(context.GetAddressOf());
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_NV12;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = render_targets ? D3D11_BIND_RENDER_TARGET : 0U;
  const std::size_t bytes = foc::video::nv12_bytes(width, height);
  for (std::size_t index = 0; index < count; ++index) {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    if (device->CreateTexture2D(&description, nullptr, texture.GetAddressOf()) < 0) {
      return {};
    }
    context->UpdateSubresource(texture.Get(), 0, nullptr, &frames.at(index * bytes), width, 0);
    textures.push_back(texture);
  }
  context->Flush();
  return textures;
}

struct Measured {
  double pictures_a_second = 0.0;
  double kilobytes_a_frame = 0.0;
  bool failed = false;
};

// `timed` pictures from the ring, after a few untimed (the first is a keyframe).
Measured measure(VideoEncoder& encoder, const std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>>& textures,
                 std::uint32_t timed, std::uint32_t frame_qp) {
  if (frame_qp != 0 && !encoder.set_frame_quantiser(frame_qp)) {
    return Measured{.failed = true};
  }
  constexpr std::uint32_t kWarm = 8;
  constexpr double kMicrosPerSecond = 1e6;
  constexpr double kKilobyte = 1024.0;
  std::vector<foc::video::EncodedFrame> out;
  std::uint64_t given = 0;
  for (; given < kWarm; ++given) {
    out.clear();
    if (!encoder.encode(*textures[given % textures.size()].Get(), given == 0, out)) {
      return Measured{.failed = true};
    }
  }
  std::uint64_t bytes = 0;
  std::uint64_t came = 0;
  const auto began = std::chrono::steady_clock::now();
  for (std::uint32_t number = 0; number < timed; ++number, ++given) {
    out.clear();
    if (!encoder.encode(*textures[given % textures.size()].Get(), false, out)) {
      return Measured{.failed = true};
    }
    for (const foc::video::EncodedFrame& frame : out) {
      bytes += frame.bytes.size();
      ++came;
    }
  }
  const auto micros =
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - began).count();
  return Measured{
      .pictures_a_second = static_cast<double>(timed) * kMicrosPerSecond / static_cast<double>(micros),
      .kilobytes_a_frame =
          came == 0 ? 0.0 : static_cast<double>(bytes) / static_cast<double>(came) / kKilobyte};
}

// `rate`: the frame rate the encoder is told (does it pace itself to it?); `only_effort` and
// `only_quality` (both non-zero... or effort 0 with quality set): one setting instead of all.
// As a cast runs (vis_host.cpp's FullSpeed): the timer at 1 ms and no power throttling - else
// waits in the encoder come in 15.6 ms ticks and every setting reads as 63 or 31.5 a second
// (measured 2026-12-07).
void full_speed() {
  PROCESS_POWER_THROTTLING_STATE state{.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION,
                                       .ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED |
                                                      PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION,
                                       .StateMask = 0};
  SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
  timeBeginPeriod(1);
}

int bench(const std::filesystem::path& file, std::uint32_t width, std::uint32_t height, Codec codec,
          std::uint32_t timed, std::string_view vendor, std::uint32_t rate, std::uint32_t only_effort,
          std::uint32_t only_quality, std::uint32_t frame_qp, bool render_targets) {
  full_speed();
  constexpr std::size_t kMostFrames = 40;
  constexpr std::array<std::uint32_t, 7> kEfforts{0, 17, 33, 50, 67, 83, 100};
  constexpr std::array<std::uint32_t, 4> kQualities{50, 70, 85, 100};
  constexpr double kBitsAKilobyte = 8.0 * 1024.0;
  constexpr double kKiloBits = 1000.0;
  std::size_t count = 0;
  const std::vector<std::byte> frames =
      read_frames(file, foc::video::nv12_bytes(width, height), kMostFrames, count);
  if (count == 0) {
    std::cout << "no frames in " << file.string() << '\n';
    return 1;
  }
  std::cout << "codec,width,height,effort,quality,pictures_a_second,kb_a_frame,kbps_at_60,frames,encoder\n";
  for (const std::uint32_t effort : kEfforts) {
    for (const std::uint32_t quality : kQualities) {
      if (only_quality != 0 && (quality != only_quality || effort != only_effort)) {
        continue;
      }
      VideoEncoder::Setup setup = speed_setup(vendor, codec, width, height, effort);
      setup.settings.quality = quality;
      setup.frames_per_second = rate;
      VideoEncoder encoder;
      if (!encoder.start(setup)) {
        std::cout << "no encoder: " << encoder.problem() << '\n';
        return 1;
      }
      const std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> textures =
          frames_on_card(encoder, frames, count, width, height, render_targets);
      if (textures.empty()) {
        std::cout << "the encoder takes no textures\n";
        return 1;
      }
      const Measured done = measure(encoder, textures, timed, frame_qp);
      if (done.failed) {
        std::cout << "failed: " << encoder.problem() << '\n';
        return 1;
      }
      std::vector<foc::video::EncodedFrame> rest;
      encoder.finish(rest);
      std::cout << foc::video::codec_name(codec) << ',' << width << ',' << height << ',' << effort << ','
                << quality << ',' << std::format("{:.1f}", done.pictures_a_second) << ','
                << std::format("{:.1f}", done.kilobytes_a_frame) << ','
                << std::format("{:.0f}",
                               done.kilobytes_a_frame * kBitsAKilobyte * kFramesPerSecond / kKiloBits)
                << ',' << count << ',' << encoder.name() << '\n'
                << std::flush;
    }
  }
  return 0;
}

// ---- paced (see the top).

int paced(const std::filesystem::path& file, std::uint32_t width, std::uint32_t height, Codec codec,
          std::uint32_t kbps, std::uint32_t effort, std::uint32_t seconds, std::uint32_t rate,
          std::string_view vendor) {
  full_speed();
  constexpr std::size_t kMostFrames = 60;
  constexpr std::uint32_t kKeyframeSeconds = 2;  // a cast's (settings.cpp default_picture_format)
  constexpr double kBitsAByte = 8.0;
  constexpr double kKiloBits = 1000.0;
  constexpr std::int64_t kNanosPerSecond = 1'000'000'000;
  std::size_t count = 0;
  const std::vector<std::byte> frames =
      read_frames(file, foc::video::nv12_bytes(width, height), kMostFrames, count);
  if (count == 0 || rate == 0) {
    std::cout << "no frames in " << file.string() << '\n';
    return 1;
  }
  VideoEncoder::Setup setup = speed_setup(vendor, codec, width, height, effort);
  setup.frames_per_second = rate;
  setup.settings.rate_control = foc::video::RateControl::ConstantBitrate;
  setup.settings.kbps = kbps;
  setup.settings.keyframe_seconds = kKeyframeSeconds;
  VideoEncoder encoder;
  if (!encoder.start(setup)) {
    std::cout << "no encoder: " << encoder.problem() << '\n';
    return 1;
  }
  // Render targets, as the pipeline's conversion makes them.
  const std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> textures =
      frames_on_card(encoder, frames, count, width, height, true);
  if (textures.empty()) {
    std::cout << "the encoder takes no textures\n";
    return 1;
  }
  std::cout << "second,given,median_us,longest_us,kbit,late,encoder\n";
  const std::chrono::nanoseconds period(kNanosPerSecond / rate);
  auto next = std::chrono::steady_clock::now();
  std::vector<foc::video::EncodedFrame> out;
  std::vector<std::int64_t> calls;
  calls.reserve(rate);
  std::uint64_t given = 0;
  for (std::uint32_t second = 0; second < seconds; ++second) {
    calls.clear();
    std::uint64_t bytes = 0;
    std::uint32_t late = 0;  // pictures whose turn had passed when the one before came back
    for (std::uint32_t number = 0; number < rate; ++number, ++given) {
      std::this_thread::sleep_until(next);
      next += period;
      const auto began = std::chrono::steady_clock::now();
      out.clear();
      if (!encoder.encode(*textures[given % textures.size()].Get(), given == 0, out)) {
        std::cout << "failed: " << encoder.problem() << '\n';
        return 1;
      }
      const auto ended = std::chrono::steady_clock::now();
      calls.push_back(std::chrono::duration_cast<std::chrono::microseconds>(ended - began).count());
      for (const foc::video::EncodedFrame& frame : out) {
        bytes += frame.bytes.size();
      }
      if (ended > next) {  // behind: the next turn from now, no burst to catch up
        ++late;
        next = ended;
      }
    }
    std::ranges::sort(calls);
    std::cout << second << ',' << rate << ',' << calls[calls.size() / 2] << ',' << calls.back() << ','
              << std::format("{:.0f}", static_cast<double>(bytes) * kBitsAByte / kKiloBits) << ',' << late
              << ',' << encoder.name() << '\n'
              << std::flush;
  }
  std::vector<foc::video::EncodedFrame> rest;
  encoder.finish(rest);
  return 0;
}

// ---- depth (see the top).

// The depth source's look: its gradient's peak in each color, opaque; and its grain, from a small
// random number generator (Numerical Recipes' LCG) seeded differently for each picture.
constexpr double kPeakRed = 70.0;
constexpr double kPeakGreen = 40.0;
constexpr double kPeakBlue = 90.0;
constexpr std::uint32_t kOpaque = 0xFF000000U;
constexpr std::uint32_t kSeed = 0x9E3779B9U;
constexpr std::uint32_t kSeedStep = 0x85EBCA6BU;
constexpr std::uint32_t kMultiplier = 1664525U;
constexpr std::uint32_t kIncrement = 1013904223U;

// Picture `index` of the depth source: a dark radial gradient (where 8 bits band) drifting, with
// grain over it that moves every picture (what bleeds bits), 8-bit B8G8R8A8.
void depth_picture(std::uint32_t index, std::uint32_t width, std::uint32_t height,
                   std::vector<std::uint32_t>& pixels) {
  pixels.resize(static_cast<std::size_t>(width) * height);
  const double centre_x = width * (0.4 + (0.01 * index));
  const double centre_y = height * 0.5;
  const double reach = std::max(width, height) * 0.8;
  std::uint32_t seed = kSeed ^ (index * kSeedStep);
  for (std::uint32_t row = 0; row < height; ++row) {
    for (std::uint32_t column = 0; column < width; ++column) {
      const double dx = column - centre_x;
      const double dy = row - centre_y;
      const double closeness = std::max(0.0, 1.0 - (std::sqrt((dx * dx) + (dy * dy)) / reach));
      seed = (seed * kMultiplier) + kIncrement;
      const int grain = static_cast<int>((seed >> 24U) % 9U) - 4;  // -4..+4
      const auto level = [&](double most) {
        return static_cast<std::uint32_t>(std::clamp(static_cast<int>(closeness * most) + grain, 0, 255));
      };
      pixels[(static_cast<std::size_t>(row) * width) + column] =
          kOpaque | (level(kPeakRed) << 16U) | (level(kPeakGreen) << 8U) | level(kPeakBlue);
    }
  }
}

// The source pictures converted at `depth` on `device`, kept (one texture each); `convert_us`: the
// conversion's time a picture on the card, waited for (the mean over `count` x 4 conversions).
std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> converted_pictures(
    ID3D11Device& device, const std::vector<ID3D11Texture2D*>& sources, std::uint32_t width,
    std::uint32_t height, foc::video::Depth depth, double& convert_us) {
  std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> kept;
  foc::video::GpuNv12 converter(device, width, height, depth);
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
  device.GetImmediateContext(context.GetAddressOf());
  const D3D11_QUERY_DESC done_description{.Query = D3D11_QUERY_EVENT, .MiscFlags = 0};
  Microsoft::WRL::ComPtr<ID3D11Query> done;
  if (device.CreateQuery(&done_description, done.GetAddressOf()) < 0) {
    return kept;
  }
  const auto wait = [&] {
    context->End(done.Get());
    BOOL finished = FALSE;
    while (context->GetData(done.Get(), &finished, sizeof(finished), 0) != S_OK || finished == FALSE) {
      std::this_thread::yield();
    }
  };
  for (ID3D11Texture2D* source : sources) {
    ID3D11Texture2D* converted = converter.convert(*source);
    if (converted == nullptr) {
      std::cout << "the conversion failed: " << converter.problem() << '\n';
      return {};
    }
    D3D11_TEXTURE2D_DESC description{};
    converted->GetDesc(&description);
    description.BindFlags = 0;
    description.MiscFlags = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> copy;
    if (device.CreateTexture2D(&description, nullptr, copy.GetAddressOf()) < 0) {
      return {};
    }
    context->CopyResource(copy.Get(), converted);
    kept.push_back(copy);
  }
  wait();
  constexpr std::size_t kTimes = 4;
  const auto began = std::chrono::steady_clock::now();
  for (std::size_t round = 0; round < kTimes; ++round) {
    for (ID3D11Texture2D* source : sources) {
      (void)converter.convert(*source);
      wait();  // (one at a time, as the pipeline converts one picture before it is given over)
    }
  }
  const auto micros =
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - began).count();
  convert_us = static_cast<double>(micros) / static_cast<double>(kTimes * sources.size());
  return kept;
}

// The source pictures on `device`, 8-bit B8G8R8A8 (as the layout's picture is made).
std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> source_pictures(ID3D11Device& device,
                                                                     std::uint32_t width,
                                                                     std::uint32_t height,
                                                                     std::uint32_t count) {
  std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> sources;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
  device.GetImmediateContext(context.GetAddressOf());
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags =
      static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE) | static_cast<UINT>(D3D11_BIND_RENDER_TARGET);
  std::vector<std::uint32_t> pixels;
  constexpr UINT kPixelBytes = 4;
  for (std::uint32_t index = 0; index < count; ++index) {
    depth_picture(index, width, height, pixels);
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    if (device.CreateTexture2D(&description, nullptr, texture.GetAddressOf()) < 0) {
      return {};
    }
    context->UpdateSubresource(texture.Get(), 0, nullptr, pixels.data(), width * kPixelBytes, 0);
    sources.push_back(texture);
  }
  return sources;
}

// The bits the stream's sequence set says (0: none read): a keyframe given first, untimed, and
// pictures after it until the encoder hands frames back.
std::uint32_t stream_bits(VideoEncoder& encoder, ID3D11Texture2D& picture) {
  constexpr int kMostTries = 8;
  std::vector<foc::video::EncodedFrame> out;
  for (int tried = 0; tried < kMostTries && out.empty(); ++tried) {
    if (!encoder.encode(picture, tried == 0, out)) {
      return 0;
    }
  }
  foc::video::VideoParameters parameters;
  for (const foc::video::EncodedFrame& frame : out) {
    foc::video::find_parameters(Codec::Hevc, frame.bytes.view(), parameters);
  }
  const std::optional<foc::video::SequenceFormat> format =
      foc::video::hevc_sequence_format(parameters.sequence);
  return format ? format->luma_bits : 0;
}

int depth_bench(std::uint32_t width, std::uint32_t height, std::uint32_t kbps, std::uint32_t timed,
                std::uint32_t rounds, std::string_view vendor) {
  using foc::video::Depth;
  full_speed();
  constexpr std::uint32_t kPictures = 16;
  constexpr double kBitsAKilobyte = 8.0 * 1024.0;
  constexpr double kKiloBits = 1000.0;
  constexpr std::uint32_t kEffortFaster = 0;  // (the Codec page's Faster, a cast's default)
  std::cout << "round,bits,convert_us,pictures_a_second,kb_a_frame,kbps_at_60,stream_bits,encoder\n";
  for (std::uint32_t round = 0; round < rounds * 2; ++round) {
    const bool ten = round % 2 == 1;
    VideoEncoder::Setup setup = speed_setup(vendor, Codec::Hevc, width, height, kEffortFaster);
    setup.depth = ten ? Depth::Ten : Depth::Eight;
    setup.settings.rate_control = foc::video::RateControl::ConstantBitrate;
    setup.settings.kbps = kbps;
    VideoEncoder encoder;
    if (!encoder.start(setup) || encoder.device() == nullptr || !encoder.gpu()) {
      std::cout << (ten ? "10" : "8") << "-bit: no encoder taking textures: " << encoder.problem() << '\n';
      return 1;
    }
    ID3D11Device& device = *encoder.device();
    const std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> sources =
        source_pictures(device, width, height, kPictures);
    std::vector<ID3D11Texture2D*> plain;
    plain.reserve(sources.size());
    for (const auto& source : sources) {
      plain.push_back(source.Get());
    }
    double convert_us = 0.0;
    const std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> pictures =
        plain.empty() ? std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>>{}
                      : converted_pictures(device, plain, width, height, setup.depth, convert_us);
    if (pictures.empty()) {
      std::cout << "no pictures on the card\n";
      return 1;
    }
    const std::uint32_t bits = stream_bits(encoder, *pictures.front().Get());
    const Measured done = measure(encoder, pictures, timed, 0);
    std::vector<foc::video::EncodedFrame> rest;
    encoder.finish(rest);
    if (done.failed) {
      std::cout << "failed: " << encoder.problem() << '\n';
      return 1;
    }
    std::cout << (round / 2) + 1 << ',' << (ten ? 10 : 8) << ',' << std::format("{:.0f}", convert_us) << ','
              << std::format("{:.1f}", done.pictures_a_second) << ','
              << std::format("{:.1f}", done.kilobytes_a_frame) << ','
              << std::format("{:.0f}", done.kilobytes_a_frame * kBitsAKilobyte * kFramesPerSecond / kKiloBits)
              << ',' << bits << ',' << encoder.name() << '\n'
              << std::flush;
  }
  return 0;
}

// ---- reports (see the top).

// What an encoder may report of its own work, and two settings beside them (codecapi.h's
// identifiers, which it offers only through a compiler extension).
struct Report {
  std::string_view name;
  GUID id;
};
constexpr std::array kReports{
    Report{.name = "frame PSNR, Y U V (AVEncVideoEnableFramePsnrYuv)",
           .id = {.Data1 = 0x2bbcdd1d,
                  .Data2 = 0xbc47,
                  .Data3 = 0x430e,
                  .Data4 = {0xb2, 0xe8, 0x64, 0x80, 0x1b, 0x47, 0xf5, 0xf0}}},
    Report{.name = "QP map by block (AVEncVideoOutputQPMapBlockSize)",
           .id = {.Data1 = 0x97038743,
                  .Data2 = 0x4ae3,
                  .Data3 = 0x44c3,
                  .Data4 = {0xa0, 0xf2, 0x5b, 0xd5, 0x8a, 0x46, 0x34, 0xef}}},
    Report{.name = "bits map by block (AVEncVideoOutputBitsUsedMapBlockSize)",
           .id = {.Data1 = 0x6c2cd11a,
                  .Data2 = 0xca3b,
                  .Data3 = 0x44bd,
                  .Data4 = {0x9a, 0x9e, 0x93, 0xb0, 0x36, 0x34, 0xc3, 0x6e}}},
    Report{.name = "SATD map by block (AVEncVideoSatdMapBlockSize)",
           .id = {.Data1 = 0x596f1106,
                  .Data2 = 0x8ce0,
                  .Data3 = 0x4302,
                  .Data4 = {0xaf, 0x79, 0xc4, 0xec, 0x67, 0xaa, 0xdc, 0x6d}}},
    Report{.name = "spatial adaptive quantisation (AVEncVideoEnableSpatialAdaptiveQuantization)",
           .id = {.Data1 = 0x659cb943,
                  .Data2 = 0x15ca,
                  .Data3 = 0x448d,
                  .Data4 = {0xb9, 0x9a, 0x87, 0x56, 0x19, 0xdb, 0x4d, 0xe4}}},
    Report{.name = "a frame's QP given (AVEncVideoEncodeQP)",
           .id = {.Data1 = 0x2cb5696b,
                  .Data2 = 0x23fb,
                  .Data3 = 0x4ce1,
                  .Data4 = {0xa0, 0xf9, 0xef, 0x5b, 0x90, 0xfd, 0x55, 0xca}}},
};

// A string Windows allocated for us.
std::string text_of(IMFActivate& from, const GUID& which) {
  wchar_t* text = nullptr;
  UINT32 length = 0;
  std::string result;
  if (from.GetAllocatedString(which, &text, &length) >= 0 && text != nullptr) {
    result = foc::to_utf8(std::wstring_view(text, length));
  }
  CoTaskMemFree(text);
  return result;
}

// Starts one listed encoder and prints what it says of each report.
void ask_reports(IMFActivate& candidate) {
  void* created = nullptr;
  if (candidate.ActivateObject(IID_IMFTransform, &created) < 0 || created == nullptr) {
    std::cout << "  did not start\n";
    return;
  }
  Microsoft::WRL::ComPtr<IMFTransform> transform;
  transform.Attach(static_cast<IMFTransform*>(created));
  Microsoft::WRL::ComPtr<IMFAttributes> attributes;
  if (transform->GetAttributes(&attributes) >= 0 && attributes != nullptr) {
    attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, 1U);
  }
  Microsoft::WRL::ComPtr<ICodecAPI> api;
  if (transform.As(&api) < 0) {
    std::cout << "  no codec settings\n";
  } else {
    for (const Report& report : kReports) {
      std::cout << "  " << report.name << ": "
                << (api->IsSupported(&report.id) == S_OK ? "supported" : "not supported")
                << (api->IsModifiable(&report.id) == S_OK ? ", settable" : "") << '\n';
    }
  }
  api.Reset();
  transform.Reset();
  candidate.ShutdownObject();
}

int reports(std::string_view vendor) {
  const foc::video::MediaFoundation media;
  if (!media.ready()) {
    std::cout << "Media Foundation did not start\n";
    return 1;
  }
  const MFT_REGISTER_TYPE_INFO output{.guidMajorType = MFMediaType_Video, .guidSubtype = MFVideoFormat_HEVC};
  IMFActivate** found = nullptr;
  UINT32 count = 0;
  if (MFTEnumEx(
          MFT_CATEGORY_VIDEO_ENCODER,
          static_cast<UINT32>(MFT_ENUM_FLAG_HARDWARE) | static_cast<UINT32>(MFT_ENUM_FLAG_SORTANDFILTER),
          nullptr, &output, &found, &count) < 0 ||
      found == nullptr) {
    std::cout << "no hardware HEVC encoder listed\n";
    return 1;
  }
  bool asked = false;
  for (IMFActivate* candidate : std::span<IMFActivate*>(found, count)) {
    if (candidate == nullptr) {
      continue;
    }
    const std::string id = text_of(*candidate, MFT_ENUM_HARDWARE_VENDOR_ID_Attribute);
    // The first of the vendor's only (Windows lists one per display output); no other is started.
    if (!asked && id.find(vendor) != std::string::npos) {
      asked = true;
      std::cout << text_of(*candidate, MFT_FRIENDLY_NAME_Attribute) << " (" << id << ")\n";
      ask_reports(*candidate);
    }
    candidate->Release();
  }
  CoTaskMemFree(static_cast<void*>(found));
  if (!asked) {
    std::cout << "no hardware HEVC encoder of " << vendor << '\n';
  }
  return asked ? 0 : 1;
}

std::string argument_or(std::span<char* const> arguments, std::size_t at, std::string_view otherwise) {
  return arguments.size() > at ? std::string(arguments.subspan(at).front()) : std::string(otherwise);
}

std::uint32_t number_or(std::span<char* const> arguments, std::size_t at, std::uint32_t otherwise) {
  constexpr int kBase = 10;
  return arguments.size() > at
             ? static_cast<std::uint32_t>(std::strtoul(arguments.subspan(at).front(), nullptr, kBase))
             : otherwise;
}

// Whether the command line asks for `mode`, with at least `least` arguments in all.
bool is_mode(std::span<char* const> arguments, std::size_t least, std::string_view mode) {
  return arguments.size() >= least && std::string_view(arguments.subspan(1).front()) == mode;
}

// encoder_probe depth [WIDTH HEIGHT] [kbps] [pictures a round] [rounds] [VEN_xxxx]
int run_depth(std::span<char* const> arguments) {
  constexpr std::uint32_t kUhdWidth = 3840;
  constexpr std::uint32_t kUhdHeight = 2160;
  constexpr std::uint32_t kKbpsDefault = 15000;
  constexpr std::uint32_t kTimed = 600;
  constexpr std::uint32_t kRounds = 3;
  constexpr std::size_t kKbpsAt = 4;
  constexpr std::size_t kTimedAt = 5;
  constexpr std::size_t kRoundsAt = 6;
  constexpr std::size_t kVendorAt = 7;
  return depth_bench(number_or(arguments, 2, kUhdWidth), number_or(arguments, 3, kUhdHeight),
                     number_or(arguments, kKbpsAt, kKbpsDefault), number_or(arguments, kTimedAt, kTimed),
                     number_or(arguments, kRoundsAt, kRounds), argument_or(arguments, kVendorAt, "VEN_8086"));
}

// encoder_probe paced FILE.nv12 WIDTH HEIGHT [hevc|h264] [kbps] [effort] [seconds] [rate] [VEN_xxxx]
int run_paced(std::span<char* const> arguments) {
  constexpr std::uint32_t kKbpsDefault = 15000;
  constexpr std::uint32_t kSeconds = 60;
  constexpr std::size_t kKbpsAt = 6;
  constexpr std::size_t kEffortAt = 7;
  constexpr std::size_t kSecondsAt = 8;
  constexpr std::size_t kRateAt = 9;
  constexpr std::size_t kVendorAt = 10;
  return paced(std::filesystem::path(arguments.subspan(2).front()), number_or(arguments, 3, 0),
               number_or(arguments, 4, 0),
               argument_or(arguments, 5, "hevc") == "h264" ? Codec::H264 : Codec::Hevc,
               number_or(arguments, kKbpsAt, kKbpsDefault), number_or(arguments, kEffortAt, 0),
               number_or(arguments, kSecondsAt, kSeconds), number_or(arguments, kRateAt, kFramesPerSecond),
               argument_or(arguments, kVendorAt, "VEN_8086"));
}

int run(std::span<char* const> arguments) {
  if (is_mode(arguments, 2, "reports")) {
    return reports(argument_or(arguments, 2, "VEN_8086"));
  }
  if (is_mode(arguments, 2, "depth")) {
    return run_depth(arguments);
  }
  if (arguments.size() >= 5 && std::string_view(arguments.subspan(1).front()) == "bench") {
    constexpr std::uint32_t kTimed = 60;
    constexpr std::size_t kVendorAt = 7;
    constexpr std::size_t kRateAt = 8;
    constexpr std::size_t kEffortAt = 9;
    constexpr std::size_t kQualityAt = 10;
    constexpr std::size_t kFrameQpAt = 11;
    constexpr std::size_t kTexturesAt = 12;
    return bench(std::filesystem::path(arguments.subspan(2).front()), number_or(arguments, 3, 0),
                 number_or(arguments, 4, 0),
                 argument_or(arguments, 5, "hevc") == "h264" ? Codec::H264 : Codec::Hevc,
                 number_or(arguments, 6, kTimed), argument_or(arguments, kVendorAt, "VEN_8086"),
                 number_or(arguments, kRateAt, kFramesPerSecond), number_or(arguments, kEffortAt, 0),
                 number_or(arguments, kQualityAt, 0), number_or(arguments, kFrameQpAt, 0),
                 argument_or(arguments, kTexturesAt, "") == "rt");
  }
  if (is_mode(arguments, 5, "paced")) {
    return run_paced(arguments);
  }
  if (arguments.size() >= 2 && std::string_view(arguments.subspan(1).front()) == "speed") {
    constexpr std::uint32_t kUhdWidth = 3840;
    constexpr std::uint32_t kUhdHeight = 2160;
    constexpr std::uint32_t kPhase = 300;
    return speed(argument_or(arguments, 2, "VEN_8086"),
                 argument_or(arguments, 3, "hevc") == "h264" ? Codec::H264 : Codec::Hevc,
                 number_or(arguments, 4, kUhdWidth), number_or(arguments, 5, kUhdHeight),
                 number_or(arguments, 6, kPhase), argument_or(arguments, 7, ""));
  }
  if (arguments.size() >= 3 && std::string_view(arguments.subspan(1).front()) == "churn") {
    constexpr int kBase = 10;
    const auto rounds =
        static_cast<std::uint32_t>(std::strtoul(arguments.subspan(2).front(), nullptr, kBase));
    if (arguments.size() >= 6) {  // the encoders' rest, in ms (see video_encoder.h)
      foc::video::set_encoder_rest(
          std::chrono::milliseconds(std::strtoul(arguments.subspan(5).front(), nullptr, kBase)));
    }
    return churn(rounds, arguments.size() >= 4 ? std::string_view(arguments.subspan(3).front()) : "VEN_10DE",
                 arguments.size() >= 5 ? std::string_view(arguments.subspan(4).front()) : "alternate");
  }
  constexpr std::uint32_t kWidth = 1920;
  constexpr std::uint32_t kHeight = 1080;
  std::uint32_t width = kWidth;
  std::uint32_t height = kHeight;
  if (arguments.size() == 3) {
    constexpr int kBase = 10;
    width = static_cast<std::uint32_t>(std::strtoul(arguments.subspan(1).front(), nullptr, kBase));
    height = static_cast<std::uint32_t>(std::strtoul(arguments.subspan(2).front(), nullptr, kBase));
  }
#ifdef FOC_PREFER_DISCRETE
  std::cout << "marked for the discrete card\n";
#else
  std::cout << "not marked\n";
#endif
  for (const Codec codec : {Codec::H264, Codec::Hevc}) {
    for (const std::string_view vendor : {"VEN_8086", "VEN_10DE", "VEN_10DE"}) {
      try_vendor(codec, vendor, width, height);
    }
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  // A crash ends the process quietly: no dialog on the screen (a churn looks for crashes).
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  try {
    return run(std::span<char* const>(argv, static_cast<std::size_t>(argc)));
  } catch (const std::exception& failure) {
    // C stdio here: iostream output can itself throw, and nothing may escape main().
    (void)std::fputs(failure.what(), stderr);
    (void)std::fputs("\n", stderr);
  } catch (...) {
    (void)std::fputs("failed\n", stderr);
  }
  return 1;
}
