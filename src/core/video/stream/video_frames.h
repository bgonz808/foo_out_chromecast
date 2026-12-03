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

#include "core/memory/buffer_pool.h"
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
  // `most` frames are kept at most. `buffers`: where the frames' bytes go back to once
  // they are sent or dropped (the encoder's - see VideoEncoder::Setup); none: freed.
  VideoFrames(std::uint32_t width, std::uint32_t height, std::uint32_t frames_per_second, std::size_t most,
              Codec codec = Codec::H264, std::shared_ptr<BufferPool<std::byte>> buffers = nullptr);

  [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
  [[nodiscard]] std::uint32_t height() const noexcept { return height_; }
  [[nodiscard]] std::uint32_t frames_per_second() const noexcept { return frames_per_second_; }
  [[nodiscard]] Codec codec() const noexcept { return codec_.load(); }
  // Before the first frame only: the encoder that was wanted would not start.
  void set_codec(Codec codec) noexcept { codec_.store(codec); }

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
  std::uint64_t take_before(std::uint64_t end, std::chrono::milliseconds timeout,
                            std::vector<EncodedFrame>& out) FOC_EXCLUDES(mutex_);
  // Frames taken and done with (their bytes copied out): emptied, their memory going
  // back to the encoder for the frames to come - none come after end(): freed then.
  void give_back(std::vector<EncodedFrame>& done) FOC_EXCLUDES(mutex_);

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

 private:
  const std::uint32_t width_;
  const std::uint32_t height_;
  const std::uint32_t frames_per_second_;
  const std::size_t most_;
  std::atomic<Codec> codec_;
  const std::shared_ptr<BufferPool<std::byte>> buffers_;

  mutable Mutex mutex_;
  mutable CondVar changed_;
  std::deque<EncodedFrame> frames_ FOC_GUARDED_BY(mutex_);
  VideoParameters parameters_ FOC_GUARDED_BY(mutex_);
  std::atomic<bool> key_wanted_{false};
  std::uint64_t next_number_ FOC_GUARDED_BY(mutex_) = 0;  // one past the newest frame pushed
  std::uint64_t decided_ FOC_GUARDED_BY(mutex_) = 0;      // everything below it pushed or held
  std::uint64_t pushed_ FOC_GUARDED_BY(mutex_) = 0;
  std::uint64_t dropped_ FOC_GUARDED_BY(mutex_) = 0;
  bool ended_ FOC_GUARDED_BY(mutex_) = false;
  SendFigures sent_ FOC_GUARDED_BY(mutex_);
  LatencyTiming sent_ages_ FOC_GUARDED_BY(mutex_);
};

}  // namespace foc::video
