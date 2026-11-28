#include "video_frames.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace foc::video {

VideoFrames::VideoFrames(std::uint32_t width, std::uint32_t height, std::uint32_t frames_per_second,
                         std::size_t most)
    : width_(width),
      height_(height),
      frames_per_second_(std::max<std::uint32_t>(frames_per_second, 1)),
      most_(std::max<std::size_t>(most, 1)) {}

void VideoFrames::push(EncodedFrame frame) {
  {
    const MutexLock lock(mutex_);
    if (frame.key) {
      // Only the parameter sets are wanted here; the frame itself is kept as it came.
      std::vector<std::byte> unused;
      H264Parameters found;
      (void)h264_frame_for_mp4(frame.bytes, unused, &found);
      if (found.complete()) {
        parameters_ = std::move(found);
      }
    }
    next_number_ = frame.number + 1;
    ++pushed_;
    frames_.push_back(std::move(frame));
    while (frames_.size() > most_) {
      frames_.pop_front();
      ++dropped_;
    }
  }
  changed_.notify_all();
}

void VideoFrames::end() {
  {
    const MutexLock lock(mutex_);
    ended_ = true;
  }
  changed_.notify_all();
}

bool VideoFrames::parameters(std::chrono::milliseconds timeout, H264Parameters& out) const {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  MutexLock lock(mutex_);
  while (!parameters_.complete() && !ended_) {
    if (!changed_.wait_until(lock, deadline)) {
      break;
    }
  }
  if (!parameters_.complete()) {
    return false;
  }
  out = parameters_;
  return true;
}

void VideoFrames::take_before(std::uint64_t end, std::chrono::milliseconds timeout,
                              std::vector<EncodedFrame>& out) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  MutexLock lock(mutex_);
  while (next_number_ < end && !ended_) {
    if (!changed_.wait_until(lock, deadline)) {
      break;
    }
  }
  while (!frames_.empty() && frames_.front().number < end) {
    out.push_back(std::move(frames_.front()));
    frames_.pop_front();
  }
}

std::uint64_t VideoFrames::pushed() const {
  const MutexLock lock(mutex_);
  return pushed_;
}

std::uint64_t VideoFrames::dropped() const {
  const MutexLock lock(mutex_);
  return dropped_;
}

}  // namespace foc::video
