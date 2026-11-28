// The encoded picture of one stream, on its way from the encoder to whoever sends
// the stream: a queue of frames in order, each with its number (frame n belongs at
// n / rate seconds).
//
// The thread that encodes pushes; the thread that sends takes "everything before
// frame N", waiting a moment if the encoder has not got that far. If nobody takes,
// the oldest frames are dropped, so memory stays bounded; the taker sees the hole in
// the numbers and must wait for the next keyframe before it carries on.
//
// It also remembers the decoder's parameter sets from the keyframes that pass
// through: a stream's description needs them before its first frame is sent.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

#include "core/sync.h"
#include "core/video/encode/h264_encoder.h"
#include "core/video/package/fmp4.h"

namespace foc::video {

class VideoFrames {
 public:
  // `most` frames are kept at most.
  VideoFrames(std::uint32_t width, std::uint32_t height, std::uint32_t frames_per_second, std::size_t most);

  [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
  [[nodiscard]] std::uint32_t height() const noexcept { return height_; }
  [[nodiscard]] std::uint32_t frames_per_second() const noexcept { return frames_per_second_; }

  // ---- the encoding side

  void push(EncodedFrame frame) FOC_EXCLUDES(mutex_);
  // No more frames will come: takers stop waiting.
  void end() FOC_EXCLUDES(mutex_);

  // ---- the sending side

  // The decoder's parameter sets, once a keyframe has passed through. Waits up to
  // `timeout` for the first one. False if there are none (yet).
  [[nodiscard]] bool parameters(std::chrono::milliseconds timeout, H264Parameters& out) const
      FOC_EXCLUDES(mutex_);

  // Moves every queued frame numbered below `end` to `out`, in order. Waits up to
  // `timeout` for the last of them (number `end` - 1) to arrive.
  void take_before(std::uint64_t end, std::chrono::milliseconds timeout, std::vector<EncodedFrame>& out)
      FOC_EXCLUDES(mutex_);

  // For figures: frames pushed, and frames dropped because nobody took them.
  [[nodiscard]] std::uint64_t pushed() const FOC_EXCLUDES(mutex_);
  [[nodiscard]] std::uint64_t dropped() const FOC_EXCLUDES(mutex_);

 private:
  const std::uint32_t width_;
  const std::uint32_t height_;
  const std::uint32_t frames_per_second_;
  const std::size_t most_;

  mutable Mutex mutex_;
  mutable CondVar changed_;
  std::deque<EncodedFrame> frames_ FOC_GUARDED_BY(mutex_);
  H264Parameters parameters_ FOC_GUARDED_BY(mutex_);
  std::uint64_t next_number_ FOC_GUARDED_BY(mutex_) = 0;  // one past the newest frame pushed
  std::uint64_t pushed_ FOC_GUARDED_BY(mutex_) = 0;
  std::uint64_t dropped_ FOC_GUARDED_BY(mutex_) = 0;
  bool ended_ FOC_GUARDED_BY(mutex_) = false;
};

}  // namespace foc::video
