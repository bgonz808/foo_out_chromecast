// Sound and picture into one stream, as it is sent: the PCM that is about to go to
// the device is encoded to FLAC block by block, the video frames that belong to the
// same stretch of time are taken from their queue, and both go out as one fragment
// of a fragmented MP4 (see fmp4.h). About a second of stream per fragment.
//
// The sound drives it. Whatever sound is given is sent, losslessly, whether or not
// the picture keeps up: if the frames for a stretch have not arrived after a short
// wait, the fragment goes out with the frames there are, and the picture resumes at
// the next keyframe. A picture must never hold up or break the sound.
//
// One muxer serves one connection. Times in the stream it writes start at zero where
// that connection starts, wherever in the audio that is.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "core/flac/encoder.h"
#include "core/pcm_stream.h"
#include "core/video/package/fmp4.h"
#include "core/video/stream/video_frames.h"

namespace foc::video {

class AvMuxer {
 public:
  // `first_frame` is the position in the audio (in frames since its start) of the
  // first PCM this muxer will be given: frame n of the video belongs at n / rate
  // seconds of that same audio. The sound is lossless FLAC, or shed as `shed` says (flac_format).
  AvMuxer(const PcmFormat& format, VideoFrames& video FOC_LIFETIMEBOUND, std::uint64_t first_frame,
          sound::Shed shed = {});

  // What goes out before anything else. Waits up to `timeout` for the video's first
  // keyframe, which the description needs. Empty if there is still none: the stream
  // cannot be started.
  [[nodiscard]] std::vector<std::byte> header(std::chrono::milliseconds timeout);

  // PCM in (whole frames, little-endian, the stream's own width), bytes to send out:
  // none until a fragment is complete, then that fragment. `patience` is how long a
  // fragment may wait for its video.
  void add(std::span<const std::byte> pcm, std::chrono::milliseconds patience, std::vector<std::byte>& out);

  // The sound still held, as a last fragment, which may wait `patience` for its video.
  void finish(std::chrono::milliseconds patience, std::vector<std::byte>& out);

  // The sound's shed retuned from its next block (FlacEncoder::retune_shed).
  void retune_shed(std::uint8_t level, sound::AdaptiveShed::Tuning tuning) {
    flac_.retune_shed(level, tuning);
  }

  // For figures: fragments written, video frames written, and video frames that had
  // to be left out (they arrived after a hole and before the next keyframe).
  // Short fragments: about a quarter of a second for the stream's first seconds, so that
  // a device starting on this connection has something to play sooner, then about half
  // for the rest of it (see frames_wanted()).
  void short_fragments() noexcept { short_fragments_ = true; }
  // The stream's first seconds, with short_fragments(): fragments are shortest and wait a
  // moment for their frames (see frames_wanted() and write_fragment()).
  [[nodiscard]] bool starting() const noexcept;

  [[nodiscard]] std::uint32_t fragments() const noexcept { return sequence_; }
  [[nodiscard]] std::uint64_t video_frames_written() const noexcept { return video_written_; }
  [[nodiscard]] std::uint64_t video_frames_skipped() const noexcept { return video_skipped_; }
  // What the fragments written so far carry, in frames of the sound on the stream's timeline
  // (the picture's frame n sits at n / rate seconds of it): their sound's end, and their
  // picture's - none before a keyframe. Once the picture keeps up they are the same; at a
  // start, where it is made behind the sound, the picture's falls seconds short (0.8-2.2 s
  // as the device was told to play, on the mock TV, 2026-12-20).
  struct SentEnds {
    std::uint64_t sound = 0;
    std::optional<std::uint64_t> picture;
  };
  [[nodiscard]] SentEnds sent_ends() const noexcept { return sent_ends_; }
  [[nodiscard]] const FlacEncoder::Tally& sound_tally() const noexcept FOC_LIFETIMEBOUND {
    return flac_.tally();
  }

 private:
  void write_fragment(std::chrono::milliseconds patience, std::vector<std::byte>& out, bool last = false);
  [[nodiscard]] std::uint64_t start_frames() const noexcept;
  void place(const EncodedFrame& frame, std::uint64_t origin_frame);
  [[nodiscard]] std::size_t frames_wanted() const noexcept;

  PcmFormat format_;
  VideoFrames* video_;
  FlacEncoder flac_;
  std::size_t spans_per_fragment_;
  bool short_fragments_ = false;

  // The sound of the fragment being built: encoded blocks, one after another.
  std::vector<std::byte> sound_;
  std::vector<FragmentSample> blocks_;
  std::size_t fragment_frames_ = 0;    // of sound, in blocks_
  std::size_t frames_in_block_ = 0;    // PCM frames given to the encoder for the block in progress
  std::uint64_t fragment_starts_ = 0;  // where the fragment being built starts, in audio frames from 0
  std::uint64_t audio_frames_ = 0;     // audio frames encoded into blocks so far, from 0
  std::uint64_t first_frame_;          // where 0 is, in the audio as a whole

  // The picture: the frames taken for the fragment being built, and of those the ones
  // it carries - written straight into the fragment, in MP4 form, once its index is.
  std::vector<EncodedFrame> taken_;
  std::vector<std::span<const std::byte>> placed_;  // (in taken_'s frames)
  std::size_t picture_bytes_ = 0;                   // theirs, in MP4 form
  std::vector<FragmentSample> picture_samples_;
  std::uint64_t next_video_ = 0;  // where the picture written so far ends (a frame number)
  SentEnds sent_ends_;
  bool video_started_ = false;    // a keyframe has been written
  bool waiting_for_key_ = false;  // frames were lost: nothing until the next keyframe
  bool asked_for_key_ = false;    // and one has been asked for
  std::uint64_t run_start_ = 0;   // where this fragment's first picture starts (a frame number)
  std::uint32_t sequence_ = 0;
  std::uint64_t video_written_ = 0;
  std::uint64_t video_skipped_ = 0;
  std::vector<std::uint32_t> sent_ages_;  // of the new pictures in the fragment being built (microseconds)
};

}  // namespace foc::video
