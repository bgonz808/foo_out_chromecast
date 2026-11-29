#include "av_test.h"

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/pcm_stream.h"
#include "core/video/encode/nv12.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/package/av_muxer.h"
#include "core/video/stream/video_frames.h"

namespace foc::tools {
namespace {

constexpr std::uint32_t kRate = kAvTestSampleRate;
constexpr std::uint32_t kWhite = 0xFFFFFF;
constexpr std::uint32_t kBar = 0xFFDC28;

// 16-bit stereo, from av_test_sample().
std::vector<std::byte> sound(std::uint32_t seconds) {
  constexpr double kFullScale = 32767.0;
  constexpr unsigned kHighByte = 8;
  constexpr std::uint32_t kByteMask = 0xFF;
  std::vector<std::byte> pcm;
  pcm.reserve(static_cast<std::size_t>(seconds) * kRate * 4);
  for (std::uint64_t frame = 0; frame < static_cast<std::uint64_t>(seconds) * kRate; ++frame) {
    const auto sample = static_cast<std::uint32_t>(
        static_cast<std::int32_t>(std::lround(av_test_sample(frame) * kFullScale)));
    for (int channel = 0; channel < 2; ++channel) {
      pcm.push_back(static_cast<std::byte>(sample & kByteMask));
      pcm.push_back(static_cast<std::byte>((sample >> kHighByte) & kByteMask));
    }
  }
  return pcm;
}

}  // namespace

// Picture `number`: a gradient, a bar that crosses once a second, and a white flash
// on the first two frames of each second.
void draw_av_test(std::vector<std::uint32_t>& picture, const AvTestSpec& spec, std::uint32_t number) {
  constexpr std::uint32_t kBarWidth = 40;
  constexpr std::uint32_t kFlashFrames = 2;
  constexpr std::uint32_t kByte = 256;
  constexpr unsigned kRedShift = 16;
  constexpr unsigned kGreenShift = 8;
  constexpr std::uint32_t kBlue = 90;
  const std::uint32_t in_second = number % spec.frames_per_second;
  const bool flash = in_second < kFlashFrames;
  const std::uint32_t bar = (in_second * spec.width) / spec.frames_per_second;
  for (std::uint32_t row = 0; row < spec.height; ++row) {
    const std::span<std::uint32_t> line =
        std::span<std::uint32_t>(picture).subspan(static_cast<std::size_t>(row) * spec.width, spec.width);
    for (std::uint32_t column = 0; column < spec.width; ++column) {
      if (flash) {
        line[column] = kWhite;
      } else if (column >= bar && column < bar + kBarWidth) {
        line[column] = kBar;
      } else {
        line[column] = (((column * kByte) / spec.width) << kRedShift) |
                       (((row * kByte) / spec.height) << kGreenShift) | kBlue;
      }
    }
  }
}

// A 1 kHz beep for the first tenth of each second, a quiet 220 Hz tone the rest of
// the time (so that a break in the sound can be heard too).
double av_test_sample(std::uint64_t frame) noexcept {
  constexpr double kBeepHz = 1000.0;
  constexpr double kToneHz = 220.0;
  constexpr double kBeepLevel = 0.5;
  constexpr double kToneLevel = 0.05;
  constexpr std::uint32_t kBeepFrames = kRate / 10;
  const double time = static_cast<double>(frame) / kRate;
  const bool beep = frame % kRate < kBeepFrames;
  constexpr double kTurn = 2.0 * std::numbers::pi;
  return (beep ? kBeepLevel : kToneLevel) * std::sin(kTurn * (beep ? kBeepHz : kToneHz) * time);
}

std::string write_av_test(std::string_view path, const AvTestSpec& spec) {
  constexpr std::size_t kPcmChunkBytes = 16384;
  video::VideoEncoder encoder;
  video::VideoEncoder::Setup setup;
  setup.width = spec.width;
  setup.height = spec.height;
  setup.frames_per_second = spec.frames_per_second;
  setup.settings.kbps = spec.kbps;
  constexpr std::uint32_t kMiddleEffort = 50;
  setup.settings.effort = kMiddleEffort;
  setup.settings.keyframe_seconds = 2;
  if (!encoder.start(setup)) {
    return encoder.problem();
  }
  std::cout << "encoder: " << encoder.name() << (encoder.hardware() ? " (hardware)" : " (software)") << '\n';

  const std::uint32_t pictures = spec.seconds * spec.frames_per_second;
  video::VideoFrames frames(spec.width, spec.height, spec.frames_per_second, pictures + 1);
  std::vector<std::uint32_t> picture(static_cast<std::size_t>(spec.width) * spec.height);
  std::vector<std::byte> nv12(video::nv12_bytes(spec.width, spec.height));
  std::vector<video::EncodedFrame> encoded;
  std::size_t video_bytes = 0;
  const auto started = std::chrono::steady_clock::now();
  for (std::uint32_t number = 0; number < pictures; ++number) {
    draw_av_test(picture, spec, number);
    video::bgra_to_nv12(picture, spec.width, spec.height, nv12);
    if (!encoder.encode(nv12, false, encoded)) {
      return encoder.problem();
    }
  }
  encoder.finish(encoded);
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  for (video::EncodedFrame& frame : encoded) {
    video_bytes += frame.bytes.size();
    frames.push(std::move(frame));
  }
  frames.end();
  std::cout << "video: " << encoded.size() << " frames, " << video_bytes
            << " bytes, drawn, converted and encoded at " << static_cast<int>(pictures / took)
            << " frames a second\n";

  const PcmFormat format{.sample_rate = kRate, .channels = 2, .bits_per_sample = 16};
  video::AvMuxer muxer(format, frames, 0);
  std::vector<std::byte> out = muxer.header(std::chrono::milliseconds(0));
  if (out.empty()) {
    return "the encoder produced no keyframe";
  }
  const std::vector<std::byte> pcm = sound(spec.seconds);
  for (std::size_t at = 0; at < pcm.size(); at += kPcmChunkBytes) {
    muxer.add(std::span<const std::byte>(pcm).subspan(at, std::min(kPcmChunkBytes, pcm.size() - at)),
              std::chrono::milliseconds(0), out);
  }
  muxer.finish(std::chrono::milliseconds(0), out);
  std::ofstream file(std::string(path), std::ios::binary);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the stream's bytes as chars
  file.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
  std::cout << "stream: " << out.size() << " bytes in " << muxer.fragments() << " fragments; "
            << muxer.video_frames_written() << " video frames written, " << muxer.video_frames_skipped()
            << " left out\n";
  return file ? std::string() : std::string("cannot write the file");
}

}  // namespace foc::tools
