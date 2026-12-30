// Where a stream stands between what the device plays and what the plugin has taken from foobar2000:
// one line of the stream's time, in frames of its sound, cut at four points -
//  - played: the device's position (its last report, carried forward);
//  - delivered: what the device has acknowledged in full (stream_server.cpp's AckedSends: TCP delivers
//    in order, so a send is there once its last byte is acknowledged);
//  - sent: what was handed to the connection (Windows' send buffer and the network hold the rest);
// the last two as far as the device can play with them (reach(), below);
//  - written: what the plugin has taken from foobar2000.
// Each stage is the stretch between two of them: on the device (delivered, not played: what plays on
// through a gap in delivery), in flight (sent, not acknowledged), waiting in the plugin (taken, not sent;
// with a picture, sound waiting for its pictures too). The sum is everything ahead of the device's
// position, which the device buffer setting bounds (pcm_stream.h's lead).
// The points are read a moment apart, so they may cross - the device's position carried past what it
// was last seen to acknowledge: each stage is clamped at none (tests/test_buffer_stages.cpp).
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>

namespace foc::buffer_stages {

struct Points {
  std::uint64_t played = 0;
  std::uint64_t delivered = 0;
  std::uint64_t sent = 0;
  std::uint64_t written = 0;
};

struct Stages {
  std::uint64_t on_device = 0;
  std::uint64_t in_flight = 0;
  std::uint64_t waiting = 0;
};

[[nodiscard]] constexpr Stages stages_of(const Points& points) noexcept {
  const std::uint64_t sent = std::min(points.sent, points.written);
  const std::uint64_t delivered = std::min(points.delivered, sent);
  const std::uint64_t played = std::min(points.played, delivered);
  return {.on_device = delivered - played, .in_flight = sent - delivered, .waiting = points.written - sent};
}

// What bytes of the stream carry, on its timeline in frames of its sound (av_muxer.h's SentEnds): the
// sound's end and, in a stream with a picture, the picture's - none before its first keyframe.
struct Carried {
  std::uint64_t sound = 0;
  bool with_picture = false;
  std::optional<std::uint64_t> picture;
};

// How far the device can play with them: with a picture it plays only what it has both of, so no further
// than the nearer end, and nowhere before the picture begins. (Where the picture is, not how many
// pictures: a time with nothing new to show is left to the picture before it, and a count of pictures
// fell behind the stream's time by ~1.7% - 0.6 s in 30 s at 1080p30, on the mock TV, 2026-12-30.)
[[nodiscard]] constexpr std::uint64_t reach(const Carried& carried) noexcept {
  if (!carried.with_picture) {
    return carried.sound;
  }
  return carried.picture ? std::min(carried.sound, *carried.picture) : 0;
}

}  // namespace foc::buffer_stages
