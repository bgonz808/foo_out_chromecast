#include "encoder_feed.h"

#include <Windows.h>

#include <algorithm>
#include <utility>

#include "core/thread_name.h"
#include "core/video/stream/picture_pace.h"

namespace foc::video {

EncoderFeed::EncoderFeed(VideoEncoder& encoder, std::chrono::microseconds frame_time,
                         std::function<void()> on_output)
    : encoder_(encoder), frame_time_(frame_time), on_output_(std::move(on_output)) {
  thread_ = std::thread([this] { run(); });
}

EncoderFeed::~EncoderFeed() {
  stop();
}

void EncoderFeed::stop() {
  {
    const MutexLock lock(mutex_);
    stopping_ = true;
  }
  changed_.notify_all();
  if (thread_.joinable()) {
    thread_.join();
  }
}

bool EncoderFeed::give(ID3D11Texture2D& nv12, bool key, std::uint32_t quantiser) {
  Picture picture;
  picture.texture = &nv12;
  picture.key = key;
  picture.quantiser = quantiser;
  return hand(picture);
}

bool EncoderFeed::give(std::span<const std::byte> nv12, bool key, std::uint32_t quantiser) {
  Picture picture;
  {
    // Into a buffer the encoder is done with, if there is one.
    const MutexLock lock(mutex_);
    picture.bytes.swap(spare_);
  }
  picture.bytes.assign(nv12.begin(), nv12.end());
  picture.key = key;
  picture.quantiser = quantiser;
  return hand(picture);
}

bool EncoderFeed::hand(Picture& picture) {
  {
    MutexLock lock(mutex_);
    while (has_waiting_ && !failed_ && !stopping_) {
      changed_.wait(lock);
    }
    if (failed_ || stopping_) {
      return false;
    }
    waiting_ = std::move(picture);
    has_waiting_ = true;
  }
  changed_.notify_all();
  return true;
}

void EncoderFeed::take(std::vector<EncodedFrame>& frames, std::vector<HandOver>& hand_overs) {
  const MutexLock lock(mutex_);
  for (EncodedFrame& frame : frames_) {
    frames.push_back(std::move(frame));
  }
  frames_.clear();
  hand_overs.insert(hand_overs.end(), hand_overs_.begin(), hand_overs_.end());
  hand_overs_.clear();
}

bool EncoderFeed::busy() const {
  const MutexLock lock(mutex_);
  return has_waiting_;
}

bool EncoderFeed::failed() const {
  const MutexLock lock(mutex_);
  return failed_;
}

std::string EncoderFeed::problem() const {
  const MutexLock lock(mutex_);
  return problem_;
}

// What came out of the encoder (and, `taken`, the hand-over of the picture it just took)
// is kept for take(), and whoever takes it is told.
void EncoderFeed::put_out(std::vector<EncodedFrame>& frames, bool taken) {
  // (A picture merely taken wakes nobody: its hand-over is read with the next frames.)
  bool anything = false;
  {
    const MutexLock lock(mutex_);
    anything = !frames.empty() || failed_;
    for (EncodedFrame& frame : frames) {
      frames_.push_back(std::move(frame));
    }
    if (taken) {
      hand_overs_.push_back(encoder_.last_hand_over());
    }
  }
  frames.clear();
  if (anything && on_output_) {
    on_output_();
  }
}

// A picture taken: if it was already waiting as the one before was done, the time since
// that one was taken is what a picture costs the encoder now (it never stood idle between).
// Measured on this thread, not by the picture's maker: that one holds frames instead of
// waiting while the encoder is busy, so its own loop never sees the encoder's time (it read
// 75 a second where 9 got through, under load - 2026-12-06).
void EncoderFeed::note_take(bool was_waiting) noexcept {
  constexpr std::chrono::seconds kForgetAfter{2};
  constexpr std::int64_t kMostUs = 1'000'000;
  const auto now = std::chrono::steady_clock::now();
  if (was_waiting && last_take_ != std::chrono::steady_clock::time_point{}) {
    const auto took = std::chrono::duration_cast<std::chrono::microseconds>(now - last_take_).count();
    pace_us_.store(learn_cost(pace_us_.load(std::memory_order_relaxed),
                              static_cast<std::uint32_t>(std::clamp<std::int64_t>(took, 0, kMostUs))),
                   std::memory_order_relaxed);
    last_waited_ = now;
  } else if (now - last_waited_ > kForgetAfter) {
    pace_us_.store(0, std::memory_order_relaxed);  // keeping up: what it could do more is not known
  }
  last_take_ = now;
}

void EncoderFeed::run() {
  name_this_thread(L"foo_out_chromecast: encoder feed");
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  // After the last picture, frames still come out of the encoder: looked for once a
  // frame's time, this many times, then not again until the next picture.
  constexpr int kLooks = 4;
  int looks_left = 0;
  std::vector<EncodedFrame> out;
  for (;;) {
    Picture picture;
    bool have = false;
    bool was_waiting = true;  // the picture was there as the one before was done (pace_us)
    {
      MutexLock lock(mutex_);
      while (!has_waiting_ && !stopping_) {
        was_waiting = false;
        if (looks_left == 0) {
          changed_.wait(lock);
        } else if (!changed_.wait_for(lock, frame_time_)) {
          break;  // time to look for frames
        }
      }
      if (has_waiting_) {
        picture = std::move(waiting_);
        waiting_ = Picture{};
        has_waiting_ = false;
        have = true;
      } else if (stopping_) {
        return;
      }
    }
    if (!have) {
      --looks_left;
      encoder_.collect(out);
      put_out(out, false);
      continue;
    }
    changed_.notify_all();  // room for the next picture
    note_take(was_waiting);
    (void)encoder_.set_frame_quantiser(picture.quantiser);
    const bool encoded = picture.texture != nullptr
                             ? encoder_.encode(*picture.texture.Get(), picture.key, out)
                             : encoder_.encode(picture.bytes, picture.key, out);
    if (!encoded) {
      {
        const MutexLock lock(mutex_);
        failed_ = true;
        problem_ = encoder_.problem();
      }
      changed_.notify_all();
      put_out(out, true);
      return;
    }
    if (!picture.bytes.empty()) {
      const MutexLock lock(mutex_);
      spare_.swap(picture.bytes);
    }
    put_out(out, true);
    looks_left = kLooks;
  }
}

}  // namespace foc::video
