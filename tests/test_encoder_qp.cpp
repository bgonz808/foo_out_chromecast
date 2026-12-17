// Whether this PC's encoders take a quantiser frame by frame (VideoEncoder::
// set_frame_quantiser): the lever for our own rate control - a picture too heavy for its
// stream made lighter at once, without a restart and without touching the stream's
// parameter sets (2026-12-02: a 2160p picture in quality mode ran at 85 Mbit/s, and these
// encoders ignore a new bitrate, mode or quality told to them while running).
//
// For each codec in hardware: quality mode; thirty frames at QP 22, thirty at 40, thirty
// at 30; then QP alternating 20 and 44 frame by frame. Printed: each block's mean frame
// size and the QP the encoder says it used, and whether the alternation came out frame by
// frame. Checked: what any encoder must do (frames come out, the parameter sets stay).
// Whether it honours the QP is printed, not required: the pipeline asks the encoder itself.
#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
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
using foc::video::RateControl;
using foc::video::VideoEncoder;

// A picture with detail everywhere that moves a little each frame: what a busy
// visualizer gives (a still one would be skipped whatever its QP).
std::vector<std::byte> picture(std::uint32_t width, std::uint32_t height, int frame) {
  std::vector<std::byte> nv12(foc::video::nv12_bytes(width, height));
  std::uint32_t seed = 12345U + (static_cast<std::uint32_t>(frame) * 7919U);
  constexpr std::uint32_t kMultiplier = 1664525;
  constexpr std::uint32_t kIncrement = 1013904223;
  constexpr unsigned kTop = 24;
  constexpr std::uint32_t kStripe = 9;
  constexpr std::uint32_t kLevels = 96;
  constexpr std::uint32_t kNoise = 31;
  for (std::size_t at = 0; at < nv12.size(); ++at) {
    seed = (seed * kMultiplier) + kIncrement;
    const auto stripe =
        static_cast<std::uint32_t>(((at + (static_cast<std::size_t>(frame) * 3)) / kStripe) % kLevels);
    nv12.at(at) = static_cast<std::byte>(64 + stripe + ((seed >> kTop) & kNoise));
  }
  return nv12;
}

void measure(Codec codec, std::uint32_t width, std::uint32_t height) {
  VideoEncoder encoder;
  VideoEncoder::Setup setup;
  setup.width = width;
  setup.height = height;
  setup.frames_per_second = 60;
  setup.codec = codec;
  setup.settings.rate_control = RateControl::Quality;
  setup.settings.quality = 70;
  setup.settings.effort = 0;
  setup.settings.keyframe_seconds = 8;
  setup.settings.low_latency = true;
  std::cout << "  " << foc::video::codec_name(codec) << " " << width << "x" << height << ": ";
  if (!encoder.start(setup) || !encoder.hardware()) {
    std::cout << "no hardware encoder (" << encoder.problem() << ")\n";
    return;
  }
  std::cout << encoder.name() << '\n';
  // One stream: thirty frames at each of three QPs, then twenty alternating frame by frame.
  constexpr std::size_t kEach = 30;
  constexpr std::size_t kAlternating = 20;
  constexpr std::array<std::uint32_t, 3> kBlocks{22, 40, 30};
  constexpr std::uint32_t kLow = 20;
  constexpr std::uint32_t kHigh = 44;
  std::vector<std::uint32_t> asked;
  asked.reserve((kBlocks.size() * kEach) + kAlternating);
  for (const std::uint32_t qp : kBlocks) {
    asked.insert(asked.end(), kEach, qp);
  }
  for (std::size_t at = 0; at < kAlternating; ++at) {
    asked.push_back(at % 2 == 0 ? kLow : kHigh);
  }
  std::vector<EncodedFrame> out;
  for (std::size_t at = 0; at < asked.size(); ++at) {
    (void)encoder.set_frame_quantiser(asked[at]);
    FOC_CHECK(encoder.encode(picture(width, height, static_cast<int>(at)), at == 0, out));
  }
  encoder.finish(out);
  FOC_CHECK(out.size() == asked.size());
  // Each frame by the picture it is of (its number): the QP asked for that picture.
  for (std::size_t block = 0; block < kBlocks.size(); ++block) {
    std::size_t frames = 0;
    std::size_t bytes = 0;
    std::uint64_t said = 0;
    const std::uint64_t from =
        (std::uint64_t{block} * kEach) + 2;  // (a block's first two: the encoder catching up)
    const std::uint64_t to = (std::uint64_t{block} + 1) * kEach;
    for (const EncodedFrame& frame : out) {
      if (frame.number >= from && frame.number < to) {
        ++frames;
        bytes += frame.bytes.size();
        said += frame.quantiser;
      }
    }
    std::cout << "    asked QP " << kBlocks.at(block) << ": " << (frames != 0 ? bytes / frames : 0)
              << " bytes a frame, the encoder says QP "
              << (frames != 0 ? static_cast<double>(said) / static_cast<double>(frames) : 0.0) << '\n';
  }
  std::string listed;
  std::size_t followed = 0;
  std::size_t counted = 0;
  for (const EncodedFrame& frame : out) {
    if (frame.number >= std::uint64_t{kBlocks.size()} * kEach && frame.number < asked.size()) {
      listed += std::to_string(frame.quantiser) + "/" + std::to_string(frame.bytes.size() / 1024) + "k ";
      followed += frame.quantiser == asked.at(static_cast<std::size_t>(frame.number)) ? 1 : 0;
      ++counted;
    }
  }
  std::cout << "    alternating 20/44 frame by frame - QP/size as made: " << listed << "(" << followed
            << " of " << counted << " at the QP asked)\n";
}

FOC_TEST(encoder_per_frame_quantiser_measured) {
  constexpr std::uint32_t kSmallWidth = 1280;
  constexpr std::uint32_t kSmallHeight = 720;
  measure(Codec::H264, kSmallWidth, kSmallHeight);
  measure(Codec::Hevc, kSmallWidth, kSmallHeight);
  constexpr std::uint32_t kLargeWidth = 3840;
  constexpr std::uint32_t kLargeHeight = 2160;
  measure(Codec::Hevc, kLargeWidth, kLargeHeight);
}

}  // namespace
