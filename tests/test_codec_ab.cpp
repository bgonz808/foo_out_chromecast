// H.264 against HEVC on the same pictures, for measuring (skipped unless asked for).
//
// The pictures come in on standard input as raw NV12, one after another, and both
// encoders get every one at the same settings. Each encoder's frames are written as
// an elementary stream (start codes, parameter sets in front of keyframes) next to
// each other, for ffmpeg to measure against the source. Nothing is stored on the way
// in, so a long run needs no disk space for the pictures. For example:
//
//   ffmpeg -i cast.mp4 -map 0:v -fps_mode passthrough -pix_fmt nv12 -f rawvideo - |
//     FOC_CODEC_AB=1920x1080x60x8000:C:/scratch/ab foc_tests codec_ab
//
// writes C:/scratch/ab.h264 and C:/scratch/ab.hevc.
#include <Windows.h>

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/video/codec.h"
#include "core/video/encode/encoder_catalog.h"
#include "core/video/encode/nv12.h"
#include "core/video/encode/video_encoder.h"
#include "testing.h"

namespace {

using foc::video::Codec;
using foc::video::EncodedFrame;
using foc::video::VideoEncoder;

struct Request {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t frames_per_second = 0;
  std::uint32_t kbps = 0;
  std::string out;  // the streams' path, without the extension
};

// "WIDTHxHEIGHTxFPSxKBPS:path"; nothing if FOC_CODEC_AB is not set or not in that form.
bool request(Request& wanted) {
  constexpr DWORD kLongest = 1024;
  std::array<char, kLongest> text{};
  const DWORD length = GetEnvironmentVariableA("FOC_CODEC_AB", text.data(), kLongest);
  if (length == 0 || length >= kLongest) {
    return false;
  }
  const std::string_view whole(text.data(), length);
  const std::size_t colon = whole.find(':');
  if (colon == std::string_view::npos) {
    return false;
  }
  const std::array<std::uint32_t*, 4> numbers{&wanted.width, &wanted.height, &wanted.frames_per_second,
                                              &wanted.kbps};
  std::string_view rest = whole.substr(0, colon);
  for (std::uint32_t* number : numbers) {
    const auto [end, error] =
        std::from_chars(std::to_address(rest.begin()), std::to_address(rest.end()), *number);
    if (error != std::errc{}) {
      return false;
    }
    rest.remove_prefix(static_cast<std::size_t>(end - std::to_address(rest.begin())));
    if (!rest.empty() && rest.front() == 'x') {
      rest.remove_prefix(1);
    }
  }
  wanted.out = std::string(whole.substr(colon + 1));
  return wanted.width != 0 && wanted.height != 0 && wanted.frames_per_second != 0 && wanted.kbps != 0;
}

// One picture from standard input; false at the end.
bool read_picture(HANDLE input, std::vector<std::byte>& picture) {
  std::size_t have = 0;
  while (have < picture.size()) {
    DWORD got = 0;
    const auto wanted = static_cast<DWORD>(picture.size() - have);
    if (ReadFile(input, std::span(picture).subspan(have).data(), wanted, &got, nullptr) == FALSE ||
        got == 0) {
      return false;
    }
    have += got;
  }
  return true;
}

struct Side {
  VideoEncoder encoder;
  std::ofstream file;
  std::vector<EncodedFrame> out;
  std::uint64_t frames = 0;
  std::uint64_t bytes = 0;
  std::uint64_t quantiser_sum = 0;
  std::uint64_t quantiser_frames = 0;

  void write() {
    for (const EncodedFrame& frame : out) {
      // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): a stream writes chars
      file.write(reinterpret_cast<const char*>(frame.bytes.data()),
                 static_cast<std::streamsize>(frame.bytes.size()));
      // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
      ++frames;
      bytes += frame.bytes.size();
      if (frame.quantiser != 0) {
        quantiser_sum += frame.quantiser;
        ++quantiser_frames;
      }
    }
    out.clear();
  }
};

void report(const Side& side, Codec codec, const Request& wanted) {
  const double seconds = static_cast<double>(side.frames) / wanted.frames_per_second;
  std::cout << "  " << foc::video::codec_name(codec) << ": " << side.encoder.name() << '\n'
            << "    " << side.frames << " frames, " << side.bytes << " bytes, "
            << (seconds > 0 ? static_cast<double>(side.bytes) * 8 / seconds / 1e6 : 0.0)
            << " Mbit/s, mean qp "
            << (side.quantiser_frames > 0
                    ? static_cast<double>(side.quantiser_sum) / static_cast<double>(side.quantiser_frames)
                    : 0.0)
            << '\n';
  for (const foc::video::SettingNote& note : side.encoder.settings_taken()) {
    std::cout << "    " << note.name << ": asked " << note.wanted << (note.accepted ? ", taken" : ", REFUSED")
              << ", now " << (note.now ? std::to_string(*note.now) : std::string("(will not say)")) << '\n';
  }
}

FOC_TEST(codec_ab_measured) {
  Request wanted;
  if (!request(wanted)) {
    std::cout << "  (FOC_CODEC_AB not set: skipped)\n";
    return;
  }
  constexpr std::uint32_t kEffort = 50;
  constexpr std::uint32_t kKeyframeSeconds = 2;
  std::array<Side, 2> sides;
  constexpr std::array<Codec, 2> kCodecs{Codec::H264, Codec::Hevc};
  for (std::size_t index = 0; index < sides.size(); ++index) {
    VideoEncoder::Setup setup;
    setup.width = wanted.width;
    setup.height = wanted.height;
    setup.frames_per_second = wanted.frames_per_second;
    setup.settings.kbps = wanted.kbps;
    setup.settings.effort = kEffort;
    setup.settings.keyframe_seconds = kKeyframeSeconds;
    setup.settings.low_latency = true;
    setup.codec = kCodecs.at(index);
    FOC_CHECK(sides.at(index).encoder.start(setup));
    sides.at(index).file.open(wanted.out + (kCodecs.at(index) == Codec::Hevc ? ".hevc" : ".h264"),
                              std::ios::binary);  // written afresh
  }
  HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
  std::vector<std::byte> picture(foc::video::nv12_bytes(wanted.width, wanted.height));
  std::uint64_t pictures = 0;
  while (read_picture(input, picture)) {
    for (Side& side : sides) {
      FOC_CHECK(side.encoder.encode(picture, pictures == 0, side.out));
      side.write();
    }
    ++pictures;
  }
  for (std::size_t index = 0; index < sides.size(); ++index) {
    sides.at(index).encoder.finish(sides.at(index).out);
    sides.at(index).write();
    report(sides.at(index), kCodecs.at(index), wanted);
    FOC_CHECK(sides.at(index).frames == pictures);
  }
  std::cout << "  " << pictures << " pictures\n";
}

}  // namespace
