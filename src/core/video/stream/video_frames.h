// The encoded picture of one stream, on its way from the encoder to whoever sends
// the stream: a queue of frames in order, each with its number (frame n belongs at
// n / rate seconds).
//
// Not every number has a frame: a picture that did not change is not encoded again,
// and the frame before it simply stays on screen longer. So the encoding side also
// says how far it has decided (decided()): a number below that with no frame is such
// a hold, while one above it may still be on its way.
//
// The thread that encodes pushes; the thread that sends takes "everything before
// frame N", waiting a moment if the encoder has not got that far. If nobody takes,
// the oldest frames are dropped, so memory stays bounded; the taker sees the hole in
// the numbers and must wait for the next keyframe before it carries on.
//
// It also remembers the decoder's parameter sets from the keyframes that pass
// through: a stream's description needs them before its first frame is sent.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <span>
#include <vector>

#include "core/sync.h"
#include "core/video/codec.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/package/fmp4.h"
#include "core/video/stats/stage_timing.h"

namespace foc::video {

// What the sending side did with the frames, counted since the queue was made.
struct SendFigures {
  std::uint64_t fragments = 0;
  std::uint64_t fragments_without_video = 0;  // the sound went out with no picture beside it
  std::uint64_t frames_written = 0;
  std::uint64_t frames_left_out = 0;  // came after a gap and before the next keyframe, or too early
  std::uint64_t audio_bytes = 0;      // FLAC, as sent
  std::uint64_t video_bytes = 0;
  std::uint64_t waits = 0;      // fragments that had to wait for their frames
  std::uint64_t waited_ms = 0;  // the sound's time spent waiting for the picture, in all
  std::uint32_t longest_wait_ms = 0;
};

class VideoFrames {
 public:
  // `most` frames are kept at most. (A frame's bytes are let go with it: back to the
  // encoder's ring, if they are in one - see VideoEncoder::Setup.)
  VideoFrames(std::uint32_t width, std::uint32_t height, std::uint32_t frames_per_second, std::size_t most,
              Codec codec = Codec::H264);

  [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
  [[nodiscard]] std::uint32_t height() const noexcept { return height_; }
  [[nodiscard]] std::uint32_t frames_per_second() const noexcept { return frames_per_second_; }
  [[nodiscard]] Codec codec() const noexcept { return codec_.load(); }
  // Before the first frame only: the encoder that was wanted would not start.
  void set_codec(Codec codec) noexcept { codec_.store(codec); }
  // The stream's bytes a second, as its maker expects them (the bitrate set, or what it
  // made if more): a fragment's buffer is made that large once, instead of grown half
  // again as the picture fills the screen (8 times a session, measured 2026-12-04).
  void expect_bytes_per_second(std::size_t bytes) noexcept { bytes_per_second_.store(bytes); }
  [[nodiscard]] std::size_t bytes_per_second() const noexcept { return bytes_per_second_.load(); }

  // ---- the encoding side

  void push(EncodedFrame frame) FOC_EXCLUDES(mutex_);
  // Every frame numbered below `end` has been pushed or is a hold.
  void decided(std::uint64_t end) FOC_EXCLUDES(mutex_);
  [[nodiscard]] std::uint64_t decided_through() const FOC_EXCLUDES(mutex_);
  // No more frames will come: takers stop waiting.
  void end() FOC_EXCLUDES(mutex_);

  // ---- the sending side

  // The decoder's parameter sets, once a keyframe has passed through. Waits up to
  // `timeout` for the first one. False if there are none (yet).
  // The encoder's parameter sets, known before this stream's first keyframe (the same
  // encoder made them for an earlier one): its header need not wait.
  void seed_parameters(const VideoParameters& known) FOC_EXCLUDES(mutex_);
  // A connection is waiting for a keyframe (it started part-way, or frames were lost):
  // the encoding side makes one at its next frame instead of the next scheduled one.
  void want_keyframe() noexcept { key_wanted_.store(true); }
  [[nodiscard]] bool take_keyframe_request() noexcept { return key_wanted_.exchange(false); }
  [[nodiscard]] bool parameters(std::chrono::milliseconds timeout, VideoParameters& out) const
      FOC_EXCLUDES(mutex_);

  // Moves every queued frame numbered below `end` to `out`, in order. Waits up to
  // `timeout` for everything below `end` to be decided. Returns how far frames were
  // decided at that moment: up to there, a number without a frame is a hold.
  // (Frames taken are let go - out.clear() - once their bytes are copied out: in a ring,
  // their room is the next frames'.)
  std::uint64_t take_before(std::uint64_t end, std::chrono::milliseconds timeout,
                            std::vector<EncodedFrame>& out) FOC_EXCLUDES(mutex_);

  // The sending side reports each fragment it wrote: how many of its frames were
  // written and left out, its bytes, and how long the sound waited for the picture.
  void note_fragment(std::uint64_t written, std::uint64_t left_out, std::uint64_t audio_bytes,
                     std::uint64_t video_bytes, std::uint32_t waited_ms) FOC_EXCLUDES(mutex_);
  [[nodiscard]] SendFigures send_figures() const FOC_EXCLUDES(mutex_);
  // The sending side reports the frames a fragment carries that show new pictures: how
  // old each picture was (microseconds since the visualizer finished it) as the fragment
  // was handed to the connection.
  void note_sent_ages(std::span<const std::uint32_t> ages_us) FOC_EXCLUDES(mutex_);
  [[nodiscard]] LatencyTiming sent_ages() const FOC_EXCLUDES(mutex_);
  void rotate_sent_ages() FOC_EXCLUDES(mutex_);
  // Frames waiting to be taken, and the number of the newest one pushed (plus one).
  [[nodiscard]] std::size_t queued() const FOC_EXCLUDES(mutex_);
  [[nodiscard]] std::uint64_t next_number() const FOC_EXCLUDES(mutex_);

  // For figures: frames pushed, and frames dropped because nobody took them.
  [[nodiscard]] std::uint64_t pushed() const FOC_EXCLUDES(mutex_);
  [[nodiscard]] std::uint64_t dropped() const FOC_EXCLUDES(mutex_);

  // ---- the device
  // How far the device has played this stream, in frames of its sound (0 until it plays):
  // the output notes it as it learns it, and the encoding side gives up the frames the
  // device would reach before they could be sent.
  void note_played(std::uint64_t sound_frames) noexcept {
    played_.store(sound_frames, std::memory_order_relaxed);
  }
  [[nodiscard]] std::uint64_t played() const noexcept { return played_.load(std::memory_order_relaxed); }
  // ---- the link (link_steps.h weighs what it carries against what the stream needs)
  // A send of the stream through to Windows (stream_server.cpp: send_view): its bytes, and the sound
  // frames the stream reaches with it.
  void note_sent(std::uint64_t sound_frames, std::uint64_t bytes) noexcept {
    sent_sound_.store(sound_frames, std::memory_order_relaxed);
    sent_bytes_.fetch_add(bytes, std::memory_order_relaxed);
  }
  // The connection's counts so far, as Windows has them (AckedSends): the bytes the device has
  // acknowledged, and the time TCP had nothing of ours to send.
  void note_connection(std::uint64_t delivered_bytes, std::uint64_t ours_ms) noexcept {
    delivered_bytes_.store(delivered_bytes, std::memory_order_relaxed);
    ours_ms_.store(ours_ms, std::memory_order_relaxed);
  }
  // The device stopped to buffer (the output, as it learns it).
  void note_stall() noexcept { stalls_.fetch_add(1, std::memory_order_relaxed); }
  [[nodiscard]] std::uint64_t sent_sound() const noexcept {
    return sent_sound_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] std::uint64_t sent_bytes() const noexcept {
    return sent_bytes_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] std::uint64_t delivered_bytes() const noexcept {
    return delivered_bytes_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] std::uint64_t ours_ms() const noexcept { return ours_ms_.load(std::memory_order_relaxed); }
  [[nodiscard]] std::uint32_t stalls() const noexcept { return stalls_.load(std::memory_order_relaxed); }

 private:
  const std::uint32_t width_;
  const std::uint32_t height_;
  const std::uint32_t frames_per_second_;
  const std::size_t most_;
  std::atomic<Codec> codec_;
  std::atomic<std::size_t> bytes_per_second_{0};

  mutable Mutex mutex_;
  mutable CondVar changed_;
  std::deque<EncodedFrame> frames_ FOC_GUARDED_BY(mutex_);
  VideoParameters parameters_ FOC_GUARDED_BY(mutex_);
  VideoParameters found_ FOC_GUARDED_BY(mutex_);  // a keyframe's, read in (its memory kept)
  std::atomic<bool> key_wanted_{false};
  std::atomic<std::uint64_t> played_{0};
  std::atomic<std::uint64_t> sent_sound_{0};
  std::atomic<std::uint64_t> sent_bytes_{0};
  std::atomic<std::uint64_t> delivered_bytes_{0};
  std::atomic<std::uint64_t> ours_ms_{0};
  std::atomic<std::uint32_t> stalls_{0};
  std::uint64_t next_number_ FOC_GUARDED_BY(mutex_) = 0;  // one past the newest frame pushed
  std::uint64_t decided_ FOC_GUARDED_BY(mutex_) = 0;      // everything below it pushed or held
  std::uint64_t pushed_ FOC_GUARDED_BY(mutex_) = 0;
  std::uint64_t dropped_ FOC_GUARDED_BY(mutex_) = 0;
  bool ended_ FOC_GUARDED_BY(mutex_) = false;
  SendFigures sent_ FOC_GUARDED_BY(mutex_);
  LatencyTiming sent_ages_ FOC_GUARDED_BY(mutex_);
};

}  // namespace foc::video
