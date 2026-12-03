// HEVC end to end on this PC's hardware encoder: pictures in, frames out, the parameter
// sets found, and the stream's description (hvc1 + hvcC) stating what the SPS says.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string_view>
#include <utility>
#include <vector>

#include "core/video/codec.h"
#include "core/video/encode/nv12.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/package/fmp4.h"
#include "testing.h"

namespace {

using foc::video::Codec;
using foc::video::EncodedFrame;
using foc::video::VideoEncoder;
using foc::video::VideoParameters;

// Where four letters occur in `data`; the size if they do not.
std::size_t find(const std::vector<std::byte>& data, std::string_view letters) {
  const auto found = std::ranges::search(
      data, letters, [](std::byte value, char letter) { return value == static_cast<std::byte>(letter); });
  return static_cast<std::size_t>(found.begin() - data.begin());
}

FOC_TEST(hevc_encodes_and_is_described_for_mp4) {
  constexpr std::uint32_t kWidth = 1280;
  constexpr std::uint32_t kHeight = 720;
  constexpr int kPictures = 30;
  VideoEncoder encoder;
  VideoEncoder::Setup setup;
  setup.width = kWidth;
  setup.height = kHeight;
  setup.frames_per_second = 30;
  setup.settings.kbps = 2000;
  setup.settings.effort = 50;
  setup.settings.keyframe_seconds = 2;
  setup.settings.low_latency = true;
  setup.codec = Codec::Hevc;
  if (!encoder.start(setup)) {
    std::cout << "  (no hardware HEVC encoder here: skipped - " << encoder.problem() << ")\n";
    return;
  }
  std::cout << "  " << encoder.name() << '\n';
  std::vector<std::byte> nv12(foc::video::nv12_bytes(kWidth, kHeight), std::byte{128});
  std::vector<EncodedFrame> out;
  for (int picture = 0; picture < kPictures; ++picture) {
    nv12.at(static_cast<std::size_t>(picture) * kWidth) = std::byte{static_cast<unsigned char>(picture * 7)};
    FOC_CHECK(encoder.encode(nv12, picture == 0, out));
  }
  encoder.finish(out);
  FOC_CHECK(out.size() == static_cast<std::size_t>(kPictures));
  FOC_CHECK(!out.empty() && out.front().key);
  if (out.empty()) {
    return;
  }

  VideoParameters parameters;
  std::vector<std::byte> converted;
  const std::size_t bytes =
      foc::video::frame_for_mp4(Codec::Hevc, out.front().bytes.view(), converted, &parameters);
  FOC_CHECK(bytes > 0);
  FOC_CHECK(parameters.codec == Codec::Hevc && parameters.complete());  // VPS, SPS and PPS

  foc::video::VideoTrack track;
  track.width = kWidth;
  track.height = kHeight;
  track.timescale = 30000;
  track.parameters = std::move(parameters);
  const std::vector<std::byte> head = foc::video::fmp4_initialisation(track);
  const std::size_t entry = find(head, "hvc1");
  const std::size_t description = find(head, "hvcC");
  FOC_CHECK(entry < head.size() && description < head.size() && find(head, "avc1") == head.size());
  // After "hvcC": version 1, then profile space (2 bits), tier (1), profile (5): Main = 1.
  constexpr std::size_t kAfterType = 4;
  FOC_CHECK(description + kAfterType + 1 < head.size() && head.at(description + kAfterType) == std::byte{1});
  if (description + kAfterType + 1 < head.size()) {
    constexpr unsigned kProfileMask = 0x1F;
    const unsigned profile = std::to_integer<unsigned>(head.at(description + kAfterType + 1)) & kProfileMask;
    std::cout << "  hvcC profile " << profile << ", " << out.size() << " frames, first "
              << out.front().bytes.size() << " bytes\n";
    FOC_CHECK(profile == 1);
  }
}

}  // namespace
