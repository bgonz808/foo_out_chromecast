#include "av_muxer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace foc::video {
namespace {

// Time units a second for the video track: 1000 to a frame.
constexpr std::uint32_t kUnitsPerFrame = 1000;

}  // namespace

AvMuxer::AvMuxer(const PcmFormat& format, VideoFrames& video, std::uint64_t first_frame)
    : format_(format),
      video_(&video),
      flac_(FlacEncoder::Format{.sample_rate = format.sample_rate,
                                .channels = format.channels,
                                .bits_per_sample = format.bits_per_sample}),
      // About a second: the number of whole blocks nearest to one.
      blocks_per_fragment_(std::max<std::size_t>(
          (format.sample_rate + (FlacEncoder::kBlockSize / 2)) / FlacEncoder::kBlockSize, 1)),
      first_frame_(first_frame) {}

std::vector<std::byte> AvMuxer::header(std::chrono::milliseconds timeout) {
  VideoTrack picture;
  picture.width = video_->width();
  picture.height = video_->height();
  picture.timescale = video_->frames_per_second() * kUnitsPerFrame;
  if (!video_->parameters(timeout, picture.parameters)) {
    return {};
  }
  AudioTrack sound;
  sound.sample_rate = format_.sample_rate;
  sound.channels = format_.channels;
  sound.bits_per_sample = format_.bits_per_sample;
  sound.stream_info = flac_stream_info(flac_.stream_header());
  return fmp4_initialisation(picture, &sound);
}

void AvMuxer::add(std::span<const std::byte> pcm, std::chrono::milliseconds patience,
                  std::vector<std::byte>& out) {
  const std::size_t frame_bytes = format_.bytes_per_frame();
  if (frame_bytes == 0) {
    return;
  }
  while (pcm.size() >= frame_bytes) {
    // The encoder is given the sound up to the end of one block at a time, so that
    // each block's size is known: a block is one sample of the audio track.
    const std::size_t wanted = FlacEncoder::kBlockSize - frames_in_block_;
    const std::size_t frames = std::min(wanted, pcm.size() / frame_bytes);
    const std::size_t before = sound_.size();
    flac_.write_pcm(pcm.first(frames * frame_bytes), sound_);
    pcm = pcm.subspan(frames * frame_bytes);
    frames_in_block_ += frames;
    if (frames_in_block_ == FlacEncoder::kBlockSize) {
      blocks_.push_back(FragmentSample{.bytes = static_cast<std::uint32_t>(sound_.size() - before),
                                       .duration = static_cast<std::uint32_t>(FlacEncoder::kBlockSize),
                                       .key = true});
      audio_frames_ += FlacEncoder::kBlockSize;
      frames_in_block_ = 0;
      if (blocks_.size() >= blocks_per_fragment_) {
        write_fragment(patience, out);
      }
    }
  }
}

void AvMuxer::finish(std::chrono::milliseconds patience, std::vector<std::byte>& out) {
  if (frames_in_block_ > 0) {
    const std::size_t before = sound_.size();
    flac_.finish(sound_);
    blocks_.push_back(FragmentSample{.bytes = static_cast<std::uint32_t>(sound_.size() - before),
                                     .duration = static_cast<std::uint32_t>(frames_in_block_),
                                     .key = true});
    audio_frames_ += frames_in_block_;
    frames_in_block_ = 0;
  }
  if (!blocks_.empty()) {
    write_fragment(patience, out);
  }
}

void AvMuxer::write_fragment(std::chrono::milliseconds patience, std::vector<std::byte>& out) {
  const std::uint64_t rate = format_.sample_rate;
  const std::uint64_t fps = video_->frames_per_second();
  // The video frames that belong before the end of this fragment's sound: frame n
  // sits at n / fps seconds of the audio as a whole.
  const std::uint64_t ends_at = first_frame_ + audio_frames_;
  const std::uint64_t end_frame = ((ends_at * fps) + (rate - 1)) / rate;
  // And where this connection's time starts, as a frame number: earlier frames are
  // from before it and are not for this stream.
  const std::uint64_t origin_frame = ((first_frame_ * fps) + (rate - 1)) / rate;
  taken_.clear();
  const std::uint64_t written_before = video_written_;
  const std::uint64_t skipped_before = video_skipped_;
  const auto wait_started = std::chrono::steady_clock::now();
  video_->take_before(end_frame, patience, taken_);
  const auto waited =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - wait_started);
  pictures_.clear();
  picture_samples_.clear();
  std::uint64_t first_written = 0;
  for (const EncodedFrame& frame : taken_) {
    // A stream can only start, or pick up after a hole, on a keyframe.
    const bool hole = frame.number != next_video_;
    if (frame.number < origin_frame || ((!video_started_ || hole) && !frame.key)) {
      video_started_ = video_started_ && !hole;
      ++video_skipped_;
      next_video_ = frame.number + 1;
      continue;
    }
    if (!picture_samples_.empty() && hole) {
      // The frame before this one stays on screen across the hole.
      picture_samples_.back().duration +=
          static_cast<std::uint32_t>((frame.number - next_video_) * kUnitsPerFrame);
    }
    const std::size_t bytes = h264_frame_for_mp4(frame.bytes, pictures_, nullptr);
    if (bytes == 0) {
      ++video_skipped_;
      continue;
    }
    if (picture_samples_.empty()) {
      first_written = frame.number;
    }
    picture_samples_.push_back(FragmentSample{
        .bytes = static_cast<std::uint32_t>(bytes), .duration = kUnitsPerFrame, .key = frame.key});
    video_started_ = true;
    next_video_ = frame.number + 1;
    ++video_written_;
  }

  std::array<TrackRun, 2> runs;
  std::size_t count = 0;
  if (!picture_samples_.empty()) {
    runs.at(count++) = TrackRun{.track = kVideoTrackId,
                                .decode_time = (first_written - origin_frame) * kUnitsPerFrame,
                                .samples = picture_samples_,
                                .data = pictures_};
  }
  runs.at(count++) =
      TrackRun{.track = kAudioTrackId, .decode_time = fragment_starts_, .samples = blocks_, .data = sound_};
  fmp4_fragment(out, ++sequence_, std::span<const TrackRun>(runs).first(count));
  video_->note_fragment(video_written_ - written_before, video_skipped_ - skipped_before, sound_.size(),
                        pictures_.size(), static_cast<std::uint32_t>(waited.count()));
  fragment_starts_ = audio_frames_;
  blocks_.clear();
  sound_.clear();
}

}  // namespace foc::video
