#include "core/video/encode/encoder_feed.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <vector>

#include "core/video/encode/nv12.h"
#include "core/video/encode/video_encoder.h"
#include "testing.h"

namespace {

using foc::video::EncodedFrame;
using foc::video::EncoderFeed;
using foc::video::HandOver;
using foc::video::nv12_bytes;
using foc::video::VideoEncoder;

// Pictures handed to the encoder's thread come out as the same number of frames, in
// order, and whoever hands them over is told that there is something to take.
FOC_TEST(encoder_feed_gives_every_picture_and_keeps_their_order) {
  constexpr std::uint32_t kWidth = 320;
  constexpr std::uint32_t kHeight = 240;
  constexpr std::uint32_t kRate = 30;
  constexpr std::uint32_t kPictures = 45;
  constexpr std::uint32_t kKbps = 800;
  constexpr int kGrey = 128;
  VideoEncoder encoder;
  VideoEncoder::Setup setup;
  setup.width = kWidth;
  setup.height = kHeight;
  setup.frames_per_second = kRate;
  setup.settings.kbps = kKbps;
  setup.settings.keyframe_seconds = 2;
  setup.settings.low_latency = true;
  if (!encoder.start(setup)) {
    std::cout << "    (no H.264 encoder here: " << encoder.problem() << ")\n";
    return;
  }
  std::vector<EncodedFrame> frames;
  std::vector<HandOver> hand_overs;
  std::atomic<int> told{0};
  {
    std::optional<EncoderFeed> feed;
    feed.emplace(encoder, std::chrono::microseconds(std::chrono::seconds(1)) / kRate, [&told] { ++told; });
    std::vector<std::byte> nv12(nv12_bytes(kWidth, kHeight));
    for (std::uint32_t number = 0; number < kPictures; ++number) {
      // A grey that changes: the caller's bytes are its own again as soon as give() returns.
      std::ranges::fill(nv12, static_cast<std::byte>((kGrey + number) % 256));
      FOC_CHECK(feed->give(nv12, number == 0));
      feed->take(frames, hand_overs);
    }
    FOC_CHECK(!feed->failed());
    feed->stop();  // what was handed over is given before its thread ends
    feed->take(frames, hand_overs);
  }
  encoder.finish(frames);
  FOC_CHECK(frames.size() == kPictures);
  bool in_order = true;
  for (std::size_t index = 0; index < frames.size(); ++index) {
    in_order = in_order && frames.at(index).number == index && !frames.at(index).bytes.empty();
  }
  FOC_CHECK(in_order);
  FOC_CHECK(!frames.empty() && frames.front().key);
  FOC_CHECK(told.load() > 0);
  std::cout << "    " << frames.size() << " frames from " << kPictures << " pictures, told " << told.load()
            << " times\n";
}

}  // namespace
