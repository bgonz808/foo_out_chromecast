#include "video_frames.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace foc::video {

VideoFrames::VideoFrames(std::uint32_t width, std::uint32_t height, std::uint32_t frames_per_second,
                         std::size_t most, Codec codec, std::shared_ptr<BufferPool<std::byte>> buffers)
    : width_(width),
      height_(height),
      frames_per_second_(std::max<std::uint32_t>(frames_per_second, 1)),
      most_(std::max<std::size_t>(most, 1)),
      codec_(codec),
      buffers_(std::move(buffers)) {}

void VideoFrames::push(EncodedFrame frame) {
  std::vector<std::byte> dropped;  // a frame nobody took: its memory goes back after the lock
  {
    const MutexLock lock(mutex_);
    if (frame.key) {
      // Only the parameter sets are wanted here; the frame itself is kept as it came.
      VideoParameters found;
      find_parameters(codec_.load(), frame.bytes, found);
      if (found.complete()) {
        parameters_ = std::move(found);
      }
    }
    next_number_ = std::max(next_number_, frame.number + 1);
    decided_ = std::max(decided_, next_number_);
    ++pushed_;
    frames_.push_back(std::move(frame));
    bool lost = false;
    while (frames_.size() > most_) {
      if (buffers_ != nullptr && dropped.capacity() == 0) {
        dropped = std::move(frames_.front().bytes);
      }
      frames_.pop_front();
      ++dropped_;
      lost = true;
    }
    if (lost) {
      frames_.front().after_loss = true;  // what came before it will never be sent
    }
  }
  changed_.notify_all();
  if (buffers_ != nullptr) {
    buffers_->give(std::move(dropped));
  }
}

void VideoFrames::give_back(std::vector<EncodedFrame>& done) {
  bool keep = buffers_ != nullptr;
  if (keep) {
    const MutexLock lock(mutex_);
    keep = !ended_;
  }
  if (keep) {
    for (EncodedFrame& frame : done) {
      buffers_->give(std::move(frame.bytes));
    }
  }
  done.clear();
}

void VideoFrames::decided(std::uint64_t end) {
  {
    const MutexLock lock(mutex_);
    if (end <= decided_) {
      return;
    }
    decided_ = end;
  }
  changed_.notify_all();
}

std::uint64_t VideoFrames::decided_through() const {
  const MutexLock lock(mutex_);
  return decided_;
}

void VideoFrames::end() {
  {
    const MutexLock lock(mutex_);
    ended_ = true;
  }
  changed_.notify_all();
}

void VideoFrames::seed_parameters(const VideoParameters& known) {
  if (!known.complete()) {
    return;
  }
  {
    const MutexLock lock(mutex_);
    if (parameters_.complete()) {
      return;
    }
    parameters_ = known;
  }
  changed_.notify_all();
}

bool VideoFrames::parameters(std::chrono::milliseconds timeout, VideoParameters& out) const {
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

std::uint64_t VideoFrames::take_before(std::uint64_t end, std::chrono::milliseconds timeout,
                                       std::vector<EncodedFrame>& out) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  MutexLock lock(mutex_);
  while (decided_ < end && !ended_) {
    if (!changed_.wait_until(lock, deadline)) {
      break;
    }
  }
  while (!frames_.empty() && frames_.front().number < end) {
    out.push_back(std::move(frames_.front()));
    frames_.pop_front();
  }
  return decided_;
}

void VideoFrames::note_fragment(std::uint64_t written, std::uint64_t left_out, std::uint64_t audio_bytes,
                                std::uint64_t video_bytes, std::uint32_t waited_ms) {
  constexpr std::uint32_t kWaitedAtAll = 1;
  const MutexLock lock(mutex_);
  ++sent_.fragments;
  sent_.fragments_without_video += written == 0 ? 1 : 0;
  sent_.frames_written += written;
  sent_.frames_left_out += left_out;
  sent_.audio_bytes += audio_bytes;
  sent_.video_bytes += video_bytes;
  if (waited_ms >= kWaitedAtAll) {
    ++sent_.waits;
    sent_.waited_ms += waited_ms;
    sent_.longest_wait_ms = std::max(sent_.longest_wait_ms, waited_ms);
  }
}

SendFigures VideoFrames::send_figures() const {
  const MutexLock lock(mutex_);
  return sent_;
}

void VideoFrames::note_sent_ages(std::span<const std::uint32_t> ages_us) {
  const MutexLock lock(mutex_);
  for (const std::uint32_t age : ages_us) {
    sent_ages_.record(age);
  }
}

LatencyTiming VideoFrames::sent_ages() const {
  const MutexLock lock(mutex_);
  return sent_ages_;
}

void VideoFrames::rotate_sent_ages() {
  const MutexLock lock(mutex_);
  sent_ages_.rotate();
}

std::size_t VideoFrames::queued() const {
  const MutexLock lock(mutex_);
  return frames_.size();
}

std::uint64_t VideoFrames::next_number() const {
  const MutexLock lock(mutex_);
  return next_number_;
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
