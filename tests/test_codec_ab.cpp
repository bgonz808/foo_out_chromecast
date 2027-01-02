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
// writes C:/scratch/ab.h264 and C:/scratch/ab.hevc. Optional: FOC_CODEC_AB_RATE (cbr,
// vbr, q and a quality 0-100: q70, or cq and a quality: that quality kept under the bitrate
// by the rate guard, a quantiser a picture, as the pipeline's Quality VBR does),
// FOC_CODEC_AB_SPEED (0-100), FOC_CODEC_AB_REFS,
// FOC_CODEC_AB_KEYSEC (seconds between keyframes; 2), FOC_CODEC_AB_SCENE (1-3: what to do at a cut),
// FOC_CODEC_AB_ENCODER (software, or a hardware vendor to try first: VEN_10DE, VEN_8086, VEN_1002;
// its pictures then go in as textures on its own card, which wakes a card that is asleep),
// FOC_CODEC_AB_THREADS (the encoder's worker threads).
#include <Windows.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/video/codec.h"
#include "core/video/encode/encoder_catalog.h"
#include "core/video/encode/nv12.h"
#include "core/video/encode/rate_guard.h"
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
  foc::video::RateControl rate = foc::video::RateControl::ConstantBitrate;
  std::uint32_t quality = 0;
  std::uint32_t speed = 50;
  std::uint32_t references = 0;
  std::uint32_t keyframe_seconds = 2;
  std::uint32_t scene_detection = 0;
  std::array<std::uint64_t, 8> keys_at{};  // pictures made keyframes besides the first (0: none)
  std::string encoder;                     // "software", a vendor id, or empty: as a cast chooses
  std::uint32_t threads = 0;               // the encoder's worker threads; 0: as it chooses
};

// An environment variable's text; empty if it is not set.
std::string environment(const char* name) {
  constexpr DWORD kLongest = 1024;
  std::array<char, kLongest> text{};
  const DWORD length = GetEnvironmentVariableA(name, text.data(), kLongest);
  return length == 0 || length >= kLongest ? std::string() : std::string(text.data(), length);
}

std::uint32_t number_in(std::string_view text, std::uint32_t otherwise) {
  std::uint32_t value = 0;
  const auto [end, error] =
      std::from_chars(std::to_address(text.begin()), std::to_address(text.end()), value);
  return error == std::errc{} && end != std::to_address(text.begin()) ? value : otherwise;
}

// The optional choices: rate control, speed, references.
void options(Request& wanted) {
  const std::string rate = environment("FOC_CODEC_AB_RATE");
  if (rate == "vbr") {
    wanted.rate = foc::video::RateControl::VariableBitrate;
  } else if (rate.starts_with("cq")) {
    wanted.rate = foc::video::RateControl::CappedQuality;
    wanted.quality = number_in(std::string_view(rate).substr(2), 0);
  } else if (!rate.empty() && rate.front() == 'q') {
    wanted.rate = foc::video::RateControl::Quality;
    wanted.quality = number_in(std::string_view(rate).substr(1), 0);
  }
  wanted.speed = number_in(environment("FOC_CODEC_AB_SPEED"), wanted.speed);
  wanted.references = number_in(environment("FOC_CODEC_AB_REFS"), 0);
  wanted.keyframe_seconds = std::max<std::uint32_t>(number_in(environment("FOC_CODEC_AB_KEYSEC"), 2), 1);
  wanted.scene_detection = number_in(environment("FOC_CODEC_AB_SCENE"), 0);
  wanted.encoder = environment("FOC_CODEC_AB_ENCODER");
  wanted.threads = number_in(environment("FOC_CODEC_AB_THREADS"), 0);
  // FOC_CODEC_AB_KEYAT=210,420: those pictures asked to be keyframes as well.
  const std::string keys = environment("FOC_CODEC_AB_KEYAT");
  std::string_view rest(keys);
  for (std::uint64_t& key : wanted.keys_at) {
    if (rest.empty()) {
      break;
    }
    const std::size_t comma = rest.find(',');
    key = number_in(rest.substr(0, comma), 0);
    rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
  }
}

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
  options(wanted);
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
  std::uint64_t out_of_order = 0;  // frames that came out before an earlier picture's
  std::uint64_t encode_us = 0;     // time spent handing pictures over and taking frames
  std::uint64_t next_number = 0;
  std::optional<foc::video::RateGuard> guard;  // (cq: the quantisers are its)
  bool started = false;

  void write() {
    for (const EncodedFrame& frame : out) {
      if (guard) {
        guard->came_out(frame.bytes.size(), frame.quantiser, frame.key);
      }
      // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): a stream writes chars
      file.write(reinterpret_cast<const char*>(frame.bytes.data()),
                 static_cast<std::streamsize>(frame.bytes.size()));
      // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
      ++frames;
      out_of_order += frame.number < next_number ? 1 : 0;
      next_number = std::max(next_number, frame.number + 1);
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
            << "    " << side.frames << " frames (" << side.out_of_order << " out of order), " << side.bytes
            << " bytes, " << (seconds > 0 ? static_cast<double>(side.bytes) * 8 / seconds / 1e6 : 0.0)
            << " Mbit/s, "
            << (side.frames > 0
                    ? static_cast<double>(side.encode_us) / 1000.0 / static_cast<double>(side.frames)
                    : 0.0)
            << " ms a frame, mean qp "
            << (side.quantiser_frames > 0
                    ? static_cast<double>(side.quantiser_sum) / static_cast<double>(side.quantiser_frames)
                    : 0.0)
            << '\n';
  for (const foc::video::SettingNote& note : side.encoder.settings_taken()) {
    std::cout << "    " << note.name << ": asked " << note.wanted << (note.accepted ? ", taken" : ", REFUSED")
              << ", now " << (note.now ? std::to_string(*note.now) : std::string("(will not say)")) << '\n';
  }
}

// One side's encoder started as asked and its file opened; not started, it says why.
void start_side(Side& side, Codec codec, const Request& wanted) {
  VideoEncoder::Setup setup;
  setup.width = wanted.width;
  setup.height = wanted.height;
  setup.frames_per_second = wanted.frames_per_second;
  setup.settings.kbps = wanted.kbps;
  setup.settings.rate_control = wanted.rate;
  setup.settings.quality = wanted.quality;
  setup.settings.references = wanted.references;
  setup.settings.effort = wanted.speed;
  setup.settings.keyframe_seconds = wanted.keyframe_seconds;
  setup.settings.scene_detection = wanted.scene_detection;
  setup.settings.low_latency = true;
  setup.worker_threads = wanted.threads;
  setup.codec = codec;
  setup.allow_hardware = wanted.encoder != "software";
  setup.software_hevc = !setup.allow_hardware;
  if (setup.allow_hardware && !wanted.encoder.empty()) {
    setup.prefer_vendor = wanted.encoder;
    setup.on_gpu = true;  // (a card that is asleep makes no encoder before its device is made)
  }
  side.started = side.encoder.start(setup);
  for (const std::string& passed : side.encoder.passed_over()) {
    std::cout << "  passed over: " << passed << '\n';
  }
  if (!side.started) {
    std::cout << "  " << foc::video::codec_name(codec) << ": no encoder: " << side.encoder.problem() << '\n';
    return;
  }
  if (wanted.rate == foc::video::RateControl::CappedQuality) {
    // (The stream's ceiling well over the bitrate kept to, as a cast's level's is.)
    foc::video::RateGuard& guard =
        side.guard.emplace(2 * wanted.kbps, wanted.frames_per_second, wanted.keyframe_seconds);
    guard.follow(wanted.kbps, foc::video::RateGuard::quantiser_of(wanted.quality));
  }
  side.file.open(wanted.out + (codec == Codec::Hevc ? ".hevc" : ".h264"),
                 std::ios::binary);  // written afresh
}

FOC_TEST(codec_ab_measured) {
  Request wanted;
  if (!request(wanted)) {
    std::cout << "  (FOC_CODEC_AB not set: skipped)\n";
    return;
  }
  std::array<Side, 2> sides;
  constexpr std::array<Codec, 2> kCodecs{Codec::H264, Codec::Hevc};
  for (std::size_t index = 0; index < sides.size(); ++index) {
    start_side(sides.at(index), kCodecs.at(index), wanted);
  }
  HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
  std::vector<std::byte> picture(foc::video::nv12_bytes(wanted.width, wanted.height));
  std::uint64_t pictures = 0;
  while (read_picture(input, picture)) {
    for (Side& side : sides) {
      if (!side.started) {
        continue;
      }
      const auto handing = std::chrono::steady_clock::now();
      const bool key = pictures == 0 || std::ranges::find(wanted.keys_at, pictures) != wanted.keys_at.end();
      if (side.guard) {
        (void)side.encoder.set_frame_quantiser(side.guard->next_quantiser(key));
      }
      FOC_CHECK(side.encoder.encode(picture, key, side.out));
      side.encode_us += static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - handing)
              .count());
      side.write();
    }
    ++pictures;
  }
  for (std::size_t index = 0; index < sides.size(); ++index) {
    if (!sides.at(index).started) {
      continue;
    }
    sides.at(index).encoder.finish(sides.at(index).out);
    sides.at(index).write();
    report(sides.at(index), kCodecs.at(index), wanted);
    FOC_CHECK(sides.at(index).frames == pictures);
  }
  std::cout << "  " << pictures << " pictures\n";
}

}  // namespace
