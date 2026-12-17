// What can change on a running encoder without changing the stream's parameter sets
// (VPS, SPS, PPS: the stream's header, which the device was set up with). For each
// change: a fresh encoder, a keyframe, frames; then the change, a keyframe, frames. The
// keyframes' parameter sets are compared byte for byte, and the frames' sizes and
// quantisers say whether the change took effect. Printed for every codec this PC
// encodes in hardware.
#include <Windows.h>

// After Windows.h: process memory figures.
#include <Psapi.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "core/video/codec.h"
#include "core/video/encode/encoder_catalog.h"
#include "core/video/encode/nv12.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/package/fmp4.h"
#include "testing.h"

namespace {

using foc::video::Codec;
using foc::video::EncodedFrame;
using foc::video::EncoderSettings;
using foc::video::RateControl;
using foc::video::VideoEncoder;
using foc::video::VideoParameters;

constexpr std::uint32_t kWidth = 1280;
constexpr std::uint32_t kHeight = 720;
constexpr std::uint32_t kRate = 60;
constexpr int kFramesEachSide = 30;
constexpr std::size_t kPictures = 4;  // taken in turn: every frame changes

using Pictures = std::array<std::vector<std::byte>, kPictures>;

// Stripes with light noise on them: enough detail that the bitrate decides the
// quantiser (full-range noise sits at the coarsest one whatever is asked).
Pictures pictures_to_encode() {
  constexpr std::uint32_t kMultiplier = 1664525;
  constexpr std::uint32_t kIncrement = 1013904223;
  constexpr unsigned kTopByte = 24;
  constexpr std::size_t kStripe = 7;
  constexpr std::uint32_t kLevels = 128;
  constexpr std::uint32_t kFloor = 64;
  constexpr std::uint32_t kNoise = 7;
  Pictures pictures;
  std::uint32_t seed = 1;
  for (std::vector<std::byte>& picture : pictures) {
    picture.resize(foc::video::nv12_bytes(kWidth, kHeight));
    for (std::size_t index = 0; index < picture.size(); ++index) {
      seed = (seed * kMultiplier) + kIncrement;
      const auto stripe = static_cast<std::uint32_t>((index / kStripe) % kLevels);
      picture.at(index) = static_cast<std::byte>(stripe + kFloor + ((seed >> kTopByte) & kNoise));
    }
  }
  return pictures;
}

struct Change {
  std::string_view name;
  EncoderSettings settings;
};

EncoderSettings base() {
  EncoderSettings settings;
  settings.rate_control = RateControl::ConstantBitrate;
  settings.kbps = 8000;
  settings.quality = 70;
  settings.effort = 50;
  settings.keyframe_seconds = 2;
  settings.low_latency = true;
  return settings;
}

std::vector<Change> changes() {
  std::vector<Change> list;
  EncoderSettings changed = base();
  changed.kbps = 2000;
  list.push_back({.name = "bitrate 8000 -> 2000", .settings = changed});
  changed = base();
  changed.kbps = 30000;
  list.push_back({.name = "bitrate 8000 -> 30000", .settings = changed});
  changed = base();
  changed.rate_control = RateControl::VariableBitrate;
  list.push_back({.name = "constant -> variable", .settings = changed});
  changed = base();
  changed.rate_control = RateControl::Quality;
  changed.quality = 90;
  list.push_back({.name = "constant -> quality 90", .settings = changed});
  changed = base();
  changed.effort = 0;
  list.push_back({.name = "speed 50 -> 0 (faster)", .settings = changed});
  changed = base();
  changed.effort = 100;
  list.push_back({.name = "speed 50 -> 100 (better)", .settings = changed});
  changed = base();
  changed.keyframe_seconds = 4;
  list.push_back({.name = "keyframes 2 s -> 4 s", .settings = changed});
  return list;
}

// Within quality mode (the user, 2026-12-06: "can you test that changing the Q (0-100) value
// must have a whole Chromecast session or track restart like we currently do in order to
// take effect? Actually test it"): the Codec page's Quality moved, from 70.
EncoderSettings quality_base() {
  EncoderSettings settings = base();
  settings.rate_control = RateControl::Quality;
  settings.quality = 70;
  return settings;
}

std::vector<Change> quality_changes() {
  constexpr std::uint32_t kHigher = 100;
  constexpr std::uint32_t kLower = 40;
  std::vector<Change> list;
  EncoderSettings changed = quality_base();
  changed.quality = kHigher;
  list.push_back({.name = "quality 70 -> 100", .settings = changed});
  changed.quality = kLower;
  list.push_back({.name = "quality 70 -> 40", .settings = changed});
  return list;
}

struct Run {
  std::size_t bytes = 0;
  double quantiser = 0.0;  // mean
};

// Encodes `count` frames (the first a keyframe) and keeps the first keyframe's
// parameter sets.
Run run(VideoEncoder& encoder, Codec codec, const Pictures& pictures, int count,
        VideoParameters& parameters) {
  std::vector<EncodedFrame> out;
  for (int index = 0; index < count; ++index) {
    FOC_CHECK(encoder.encode(pictures.at(static_cast<std::size_t>(index) % kPictures), index == 0, out));
  }
  encoder.collect(out);
  Run result;
  std::uint64_t quantisers = 0;
  bool kept = false;
  for (const EncodedFrame& frame : out) {
    result.bytes += frame.bytes.size();
    quantisers += frame.quantiser;
    if (frame.key && !kept) {
      std::vector<std::byte> unused;
      VideoParameters found;
      (void)foc::video::frame_for_mp4(codec, frame.bytes.view(), unused, &found);
      if (found.complete()) {
        parameters = found;
        kept = true;
      }
    }
  }
  result.quantiser = out.empty() ? 0.0 : static_cast<double>(quantisers) / static_cast<double>(out.size());
  return result;
}

// Which of the parameter sets differ.
std::string differences(const VideoParameters& before, const VideoParameters& after) {
  std::string text;
  if (before.video != after.video) {
    text += " VPS";
  }
  if (before.sequence != after.sequence) {
    text += " SPS";
  }
  if (before.picture != after.picture) {
    text += " PPS";
  }
  return text.empty() ? "same" : "CHANGED:" + text;
}

std::string refused_settings(const VideoEncoder& encoder) {
  std::string refused;
  for (const foc::video::SettingNote& note : encoder.settings_taken()) {
    if (!note.accepted) {
      refused += " " + std::string(note.name);
    }
  }
  return refused;
}

bool start_encoder(VideoEncoder& encoder, Codec codec, const EncoderSettings& settings) {
  VideoEncoder::Setup setup;
  setup.width = kWidth;
  setup.height = kHeight;
  setup.frames_per_second = kRate;
  setup.settings = settings;
  setup.codec = codec;
  return encoder.start(setup);
}

// Each change two ways: told to the running encoder (live), and given to a fresh one
// (restart: the same stream could go on if its parameter sets are the same).
void measure(Codec codec, const Pictures& pictures, const EncoderSettings& from,
             const std::vector<Change>& list) {
  std::cout << "  " << foc::video::codec_name(codec) << " (1280x720 at 60):\n";
  for (const Change& change : list) {
    VideoEncoder encoder;
    if (!start_encoder(encoder, codec, from)) {
      std::cout << "    (no hardware encoder: skipped)\n";
      return;
    }
    VideoParameters before;
    VideoParameters live;
    VideoParameters fresh;
    const Run first = run(encoder, codec, pictures, kFramesEachSide, before);
    const bool taken = encoder.retune(change.settings);
    const Run second = run(encoder, codec, pictures, kFramesEachSide, live);
    VideoEncoder restarted;
    FOC_CHECK(start_encoder(restarted, codec, change.settings));
    const Run third = run(restarted, codec, pictures, kFramesEachSide, fresh);
    std::cout << "    " << change.name
              << "\n      live: " << (taken ? "taken" : "REFUSED:" + refused_settings(encoder))
              << ", parameter sets " << differences(before, live) << ", frames "
              << first.bytes / kFramesEachSide << " -> " << second.bytes / kFramesEachSide << " bytes, qp "
              << first.quantiser << " -> " << second.quantiser << "\n      restart: parameter sets "
              << differences(before, fresh) << ", frames " << third.bytes / kFramesEachSide << " bytes, qp "
              << third.quantiser << '\n';
    FOC_CHECK(before.complete() && live.complete() && fresh.complete());
  }
}

// Our own way (the rate guard's): the running encoder in quality mode, a quantiser given with
// every picture from one frame on - no new encoder, no new parameter sets.
void ours(Codec codec, const Pictures& pictures) {
  constexpr std::uint32_t kFiner = 20;
  constexpr std::uint32_t kCoarser = 40;
  for (const std::uint32_t qp : {kFiner, kCoarser}) {
    VideoEncoder encoder;
    if (!start_encoder(encoder, codec, quality_base())) {
      return;
    }
    VideoParameters before;
    VideoParameters after;
    const Run first = run(encoder, codec, pictures, kFramesEachSide, before);
    const bool taken = encoder.set_frame_quantiser(qp);
    const Run second = run(encoder, codec, pictures, kFramesEachSide, after);
    std::cout << "  " << foc::video::codec_name(codec) << " quality 70, then a quantiser of " << qp
              << " with each picture (ours): " << (taken ? "taken" : "REFUSED") << ", parameter sets "
              << differences(before, after) << ", frames " << first.bytes / kFramesEachSide << " -> "
              << second.bytes / kFramesEachSide << " bytes, qp " << first.quantiser << " -> "
              << second.quantiser << '\n';
  }
}

// This process's private memory, in MB.
double private_megabytes() {
  constexpr double kMegabyte = 1024.0 * 1024.0;
  PROCESS_MEMORY_COUNTERS_EX counters{};
  counters.cb = sizeof(counters);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the API takes the base struct
  (void)GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                             sizeof(counters));
  return static_cast<double>(counters.PrivateUsage) / kMegabyte;
}

FOC_TEST(encoder_retune_measured) {
  const Pictures pictures = pictures_to_encode();
  const double at_start = private_megabytes();
  // The first encoder of each codec loads the drivers, which stay: not counted.
  for (const Codec codec : {Codec::H264, Codec::Hevc}) {
    VideoEncoder warm_up;
    VideoParameters unused;
    if (start_encoder(warm_up, codec, base())) {
      (void)run(warm_up, codec, pictures, kFramesEachSide, unused);
    }
  }
  const double before = private_megabytes();
  std::cout << "  private memory " << at_start << " MB at the start, " << before
            << " MB after one encoder of each codec" << '\n';
  measure(Codec::H264, pictures, base(), changes());
  measure(Codec::Hevc, pictures, base(), changes());
  measure(Codec::H264, pictures, quality_base(), quality_changes());
  measure(Codec::Hevc, pictures, quality_base(), quality_changes());
  ours(Codec::H264, pictures);
  ours(Codec::Hevc, pictures);
  // Every encoder above is gone: what they held must be too. Before encoders were shut
  // down on destruction, 28 kept 1756 MB (about 63 MB each, which also ran a 32-bit
  // process out of room); since, the heap and driver pools level off (Intel: +83 MB,
  // flat from encoder to encoder).
  constexpr double kMostGrowthMb = 256.0;
  const double after = private_megabytes();
  std::cout << "  private memory " << before << " -> " << after << " MB over 28 more encoders" << '\n';
  FOC_CHECK(after - before < kMostGrowthMb);
}

}  // namespace
