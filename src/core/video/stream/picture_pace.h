// The picture's pace at a stream's start (frames on demand), as plain reckoning so that it
// can be tested without an encoder.
//
// A start hands the picture seconds of sound at once (the device's buffer is filled before
// it plays), and the device must find start_rules::kPictureMarginMs of picture made when it
// begins - frames it would reach sooner are given up in a row, a still. At 2160p60 HEVC
// speed Better this PC's encoder takes ~80 pictures a second: 2.25 s of picture is 1.7 s of
// encoding, where the start had ~0.75 (the cast simulator, 2026-12-05: a 0.7 s still a second
// into every start). So while the device does not play yet, one frame in k gets a new
// picture - evenly, the fewest k that bring the picture there in time - and every frame
// again once it is there.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace foc::video {

// The stride for a start: one frame in the returned number gets a new picture, the fewest
// that bring the picture from `made` to `target` frames within `left` at the encoder's
// pace (a picture each `cost_us`, as measured). 1 once there, or while the pace is not
// known; at most `most`.
[[nodiscard]] constexpr std::uint32_t start_stride(std::uint64_t made, std::uint64_t target,
                                                   std::uint32_t cost_us, std::chrono::microseconds left,
                                                   std::uint32_t most) noexcept {
  if (made >= target || cost_us == 0) {
    return 1;
  }
  const auto pictures =
      static_cast<std::uint64_t>(std::max<std::chrono::microseconds::rep>(left.count(), 0)) / cost_us;
  if (pictures == 0) {
    return std::max<std::uint32_t>(most, 1);
  }
  const std::uint64_t stride = (target - made + pictures - 1) / pictures;
  return static_cast<std::uint32_t>(std::clamp<std::uint64_t>(stride, 1, std::max<std::uint32_t>(most, 1)));
}

// The encoder's pace as it is learned, a picture at a time: what one costs (microseconds),
// smoothed - a slower picture believed sooner than a faster one (the start's first pictures
// are its slowest, and a pace overstated gives up frames). 0: none measured yet.
[[nodiscard]] constexpr std::uint32_t learn_cost(std::uint32_t cost_us, std::uint32_t sample_us) noexcept {
  constexpr std::uint32_t kMostUs = 1'000'000;
  constexpr std::uint32_t kSlower = 2;  // of 8: a slower picture
  constexpr std::uint32_t kFaster = 1;  // of 8: a faster one
  constexpr std::uint32_t kEighths = 8;
  const std::uint32_t sample = std::min(sample_us, kMostUs);
  if (cost_us == 0) {
    return sample;
  }
  const std::uint32_t weight = sample > cost_us ? kSlower : kFaster;
  return static_cast<std::uint32_t>(((static_cast<std::uint64_t>(cost_us) * (kEighths - weight)) +
                                     (static_cast<std::uint64_t>(sample) * weight)) /
                                    kEighths);
}

}  // namespace foc::video
