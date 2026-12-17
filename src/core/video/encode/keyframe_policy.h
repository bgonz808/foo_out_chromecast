// When a frame is to be a keyframe, and why - every rule in one place, a pure function of
// what it is told: no clock, no encoder (tests/test_keyframe_policy.cpp). The pipeline
// tells it what happens (a stream starts, a connection asks, a new cover shows, a frame is
// given, a keyframe comes out) and asks it before each frame.
//
// The rules (2026-12-06, measured at 2160p HEVC: a keyframe at a full cut costs what the
// predicted frame there would; at a partial change, like a new cover, about twice; frames
// after a keyframe cost the same either way):
//  - a stream's first frame (Start);
//  - a connection that started part-way, or lost frames: the next frame, always (Resume);
//  - the schedule: `every` frames after the last keyframe, whatever made it (Interval) -
//    the most a decoder may go without one;
//  - a new cover in the layout (PictureChange), when switched on, not within `not_within`
//    frames of the last keyframe (a stream's first cover comes just after its first one);
//  - one the encoder made of its own (Encoder): the schedule counts from it too.
// The first reason asked for stands until the keyframe is given.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <utility>

#include "core/video/stats/video_stats.h"

namespace foc::video {

// A keyframe's reason in words (the Video page, the trace).
[[nodiscard]] constexpr std::string_view keyframe_reason_name(KeyframeReason reason) noexcept {
  switch (reason) {
    case KeyframeReason::Start:
      return "start of a stream";
    case KeyframeReason::Interval:
      return "interval";
    case KeyframeReason::TrackChange:
      return "track change";
    case KeyframeReason::PictureChange:
      return "new cover";
    case KeyframeReason::Resume:
      return "connection asked";
    case KeyframeReason::Fragment:
      return "fragment";
    case KeyframeReason::Encoder:
      return "encoder's own";
    case KeyframeReason::None:
      break;
  }
  return "-";
}

class KeyframePolicy {
 public:
  struct Settings {
    std::uint64_t every = 0;       // frames from one keyframe to the next scheduled (0: none)
    std::uint64_t not_within = 0;  // frames: a new cover's keyframe not this soon after one
    bool at_cover = true;          // a keyframe where a new cover shows
  };

  explicit KeyframePolicy(Settings settings) noexcept : settings_(settings) {}

  // A new stream: its first frame (number 0) is a keyframe.
  void stream_started() noexcept {
    last_key_ = 0;
    asked_at_ = 0;
    asked_why_ = KeyframeReason::None;
    wanted_ = KeyframeReason::Start;
  }

  // A connection started part-way, or lost frames: it can only start on a keyframe.
  void connection_asked() noexcept { want(KeyframeReason::Resume); }

  // A new cover shows from frame `next` on.
  void cover_changed(std::uint64_t next) noexcept {
    if (settings_.at_cover && next - std::min(next, last_key_) >= settings_.not_within) {
      want(KeyframeReason::PictureChange);
    }
  }

  // Before frame `frame` is made: whether it is to be a keyframe, and why (None: not).
  [[nodiscard]] KeyframeReason due(std::uint64_t frame) noexcept {
    if (settings_.every != 0 && frame - std::min(frame, last_key_) >= settings_.every) {
      want(KeyframeReason::Interval);
    }
    return wanted_;
  }

  // Whether the next frame is to be one (as due() last said, or asked for since).
  [[nodiscard]] bool wanted() const noexcept { return wanted_ != KeyframeReason::None; }

  // Frame `frame` is given to the encoder: a keyframe asked for if one was wanted (its
  // reason), the schedule counted from it.
  KeyframeReason given(std::uint64_t frame) noexcept {
    const KeyframeReason why = std::exchange(wanted_, KeyframeReason::None);
    if (why != KeyframeReason::None) {
      last_key_ = frame;
      asked_at_ = frame;
      asked_why_ = why;
    }
    return why;
  }

  // Frame `frame` came out of the encoder a keyframe: why (Encoder: not asked for). The
  // schedule counts from the latest keyframe, whoever made it.
  [[nodiscard]] KeyframeReason came_out(std::uint64_t frame) noexcept {
    last_key_ = std::max(last_key_, frame);
    return frame == asked_at_ && asked_why_ != KeyframeReason::None ? asked_why_ : KeyframeReason::Encoder;
  }

  [[nodiscard]] std::uint64_t last_key() const noexcept { return last_key_; }

 private:
  void want(KeyframeReason why) noexcept {
    if (wanted_ == KeyframeReason::None) {
      wanted_ = why;
    }
  }

  Settings settings_;
  std::uint64_t last_key_ = 0;                       // the last keyframe of the stream
  std::uint64_t asked_at_ = 0;                       // the frame the last keyframe was asked for
  KeyframeReason wanted_ = KeyframeReason::Start;    // for the next frame (None: not)
  KeyframeReason asked_why_ = KeyframeReason::None;  // why at asked_at_
};

}  // namespace foc::video
