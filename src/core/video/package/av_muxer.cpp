#include "av_muxer.h"

#include "core/diagnostics/moved_bytes.h"
#include "core/timing/start_timeline.h"
#include "core/video/stream/frame_timing.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <vector>

namespace foc::video {
namespace {

// Time units a second for the video track: 1000 to a frame.
constexpr std::uint32_t kUnitsPerFrame = 1000;

}  // namespace

AvMuxer::AvMuxer(const PcmFormat& format, VideoFrames& video, std::uint64_t first_frame, sound::Shed shed)
    : format_(format),
      video_(&video),
      flac_(flac_format(format, shed)),
      // About a second: the number of whole spans nearest to one.
      spans_per_fragment_(std::max<std::size_t>(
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
    const std::size_t block = flac_.block_size();
    const std::size_t wanted = block - frames_in_block_;
    const std::size_t frames = std::min(wanted, pcm.size() / frame_bytes);
    const std::size_t before = sound_.size();
    flac_.write_pcm(pcm.first(frames * frame_bytes), sound_);
    pcm = pcm.subspan(frames * frame_bytes);
    frames_in_block_ += frames;
    if (frames_in_block_ == block) {
      blocks_.push_back(FragmentSample{.bytes = static_cast<std::uint32_t>(sound_.size() - before),
                                       .duration = static_cast<std::uint32_t>(block),
                                       .key = true});
      audio_frames_ += block;
      fragment_frames_ += block;
      frames_in_block_ = 0;
      if (fragment_frames_ >= frames_wanted()) {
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
    fragment_frames_ += frames_in_block_;
    frames_in_block_ = 0;
  }
  if (!blocks_.empty()) {
    write_fragment(patience, out, true);
  }
}

// Frames of sound in the fragment being built: about a second's spans of the long block, or with
// short_fragments() a quarter of them for the stream's first seconds (the start: see starting()),
// then half for the rest of it. Spans, whatever the blocks' size: short blocks are cut in the same
// fragments as long ones (cut by their own count, a start's were 30% longer - 0.24 s, not 0.19, at
// 44.1 kHz - and the TV stopped 6-7 s in 4 times in 9 casts, against 0 in 9: 2026-12-25), and a
// stream whose block size changes is cut by its frames. A device can use a fragment only when it has all of
// it, and one is cut only when the sound reaches its end - on a slow link some 2 s ahead of the device - so a
// fragment of a second has a second to arrive, half of one 1.6 s. At a start, short ones also keep the
// picture's first frames - megabytes, when they came in one fragment - in pieces the device reads as they
// come. Fragments went to a whole second 6 s in until 2026-12-25: the TV, its link still warming up there,
// stopped at 6-7 s in 1 cast in 13.
std::size_t AvMuxer::frames_wanted() const noexcept {
  constexpr std::size_t kQuarter = 4;
  if (!short_fragments_) {
    return spans_per_fragment_ * FlacEncoder::kBlockSize;
  }
  const std::size_t quarter = std::max<std::size_t>(spans_per_fragment_ / kQuarter, 1);
  return (starting() ? quarter : std::min(spans_per_fragment_, quarter * 2)) * FlacEncoder::kBlockSize;
}

// The stream's first seconds: what the device holds before it plays, and a little more.
std::uint64_t AvMuxer::start_frames() const noexcept {
  constexpr std::uint64_t kStartSeconds = 3;
  return kStartSeconds * format_.sample_rate;
}

bool AvMuxer::starting() const noexcept {
  return short_fragments_ && audio_frames_ <= start_frames();
}

// One frame taken from the queue: into this fragment's picture, or left out.
void AvMuxer::place(const EncodedFrame& frame, std::uint64_t origin_frame) {
  if (frame.number < origin_frame) {
    ++video_skipped_;  // from before this connection's start
    return;
  }
  if (frame.number < next_video_) {
    // Too late: its time has gone out already. Frames after it may refer to it, so
    // the picture waits for a keyframe (asked for at once).
    ++video_skipped_;
    waiting_for_key_ = true;
    video_->want_keyframe();
    asked_for_key_ = true;
    return;
  }
  // After frames were lost on the way, and at the very start, the picture can only
  // (re)start on a keyframe: one is asked for at once.
  waiting_for_key_ = waiting_for_key_ || frame.after_loss || !video_started_;
  if (waiting_for_key_ && !frame.key) {
    if (!asked_for_key_) {
      video_->want_keyframe();
      asked_for_key_ = true;
    }
    ++video_skipped_;
    return;
  }
  asked_for_key_ = false;
  const std::size_t bytes = frame_for_mp4_bytes(video_->codec(), frame.bytes.view());
  if (bytes == 0) {
    ++video_skipped_;
    waiting_for_key_ = true;
    return;
  }
  // The frames between the one before and this one were holds: the one before stays
  // on screen through them. If the one before went out in an earlier fragment, this
  // one starts early instead, so that the picture has no gap.
  std::uint64_t starts = frame.number;
  if (picture_samples_.empty()) {
    run_start_ = video_started_ ? next_video_ : frame.number;
    starts = run_start_;
  } else {
    picture_samples_.back().duration +=
        static_cast<std::uint32_t>((frame.number - next_video_) * kUnitsPerFrame);
  }
  placed_.push_back(frame.bytes.view());
  picture_bytes_ += bytes;
  picture_samples_.push_back(
      FragmentSample{.bytes = static_cast<std::uint32_t>(bytes),
                     .duration = static_cast<std::uint32_t>((frame.number + 1 - starts) * kUnitsPerFrame),
                     .key = frame.key});
  video_started_ = true;
  waiting_for_key_ = false;
  next_video_ = frame.number + 1;
  ++video_written_;
  if (frame.finished != std::chrono::steady_clock::time_point{}) {
    constexpr long long kLongest = 0xFFFFFFFF;
    sent_ages_.push_back(static_cast<std::uint32_t>(std::clamp<long long>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() -
                                                              frame.finished)
            .count(),
        0, kLongest)));
  }
}

void AvMuxer::write_fragment(std::chrono::milliseconds patience, std::vector<std::byte>& out, bool last) {
  const std::size_t out_before = out.size();
  const FrameTiming timing(video_->frames_per_second());
  // The video frames that belong before the end of this fragment's sound: frame n
  // sits at n / rate seconds of the audio as a whole.
  const std::uint64_t end_frame = timing.first_frame_at(first_frame_ + audio_frames_, format_.sample_rate);
  // And where this connection's time starts, as a frame number: earlier frames are
  // from before it and are not for this stream.
  const std::uint64_t origin_frame = timing.first_frame_at(first_frame_, format_.sample_rate);
  taken_.clear();
  const std::uint64_t written_before = video_written_;
  const std::uint64_t skipped_before = video_skipped_;
  const auto wait_started = std::chrono::steady_clock::now();
  // At a start the sound comes in a rush and the picture is made behind it. Nothing
  // plays yet, so there - and only there - a fragment waits a moment for its frames:
  // sound and picture reach the device together, and it is not told to play holding
  // seconds of sound and a fraction of the picture. Later the sound never waits.
  constexpr std::chrono::milliseconds kStartPatience{150};
  if (starting()) {
    patience = std::max(patience, kStartPatience);
  }
  const std::uint64_t decided = video_->take_before(end_frame, patience, taken_);
  const auto waited =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - wait_started);
  placed_.clear();
  picture_bytes_ = 0;
  picture_samples_.clear();
  for (const EncodedFrame& frame : taken_) {
    place(frame, origin_frame);
  }
  // Holds up to the end of this fragment: the last picture stays on screen until then.
  // At the very end the frames not made yet never will be: it stays on screen to the
  // end of the sound.
  if (!picture_samples_.empty() && (decided >= end_frame || last) && end_frame > next_video_) {
    picture_samples_.back().duration +=
        static_cast<std::uint32_t>((end_frame - next_video_) * kUnitsPerFrame);
    next_video_ = end_frame;
  }

  std::array<TrackRun, 2> runs;
  std::size_t count = 0;
  if (!picture_samples_.empty()) {
    start_timeline::reached(start_timeline::Stage::Picture);
    runs.at(count++) = TrackRun{.track = kVideoTrackId,
                                .decode_time = (run_start_ - origin_frame) * kUnitsPerFrame,
                                .samples = picture_samples_,
                                .data = {}};  // (written below, frame by frame)
  }
  runs.at(count++) =
      TrackRun{.track = kAudioTrackId, .decode_time = fragment_starts_, .samples = blocks_, .data = sound_};
  // Room for the whole fragment at once - half as large again when it must grow - not
  // a reallocation part-way through it. (Its index: a few boxes, 12 bytes a sample.)
  constexpr std::size_t kIndexBoxes = 256;
  constexpr std::size_t kIndexPerSample = 12;
  const std::size_t needed = out.size() + kIndexBoxes +
                             (kIndexPerSample * (picture_samples_.size() + blocks_.size())) + picture_bytes_ +
                             sound_.size();
  if (out.capacity() < needed) {
    out.reserve(needed + (needed / 2));
  }
  (void)fmp4_fragment_head(out, ++sequence_, std::span<const TrackRun>(runs).first(count));
  for (const std::span<const std::byte> frame : placed_) {
    (void)frame_for_mp4(video_->codec(), frame, out, nullptr);
  }
  out.insert(out.end(), sound_.begin(), sound_.end());
  placed_.clear();
  taken_.clear();  // written into the fragment: their room in the ring is the next frames'
  video_->note_fragment(video_written_ - written_before, video_skipped_ - skipped_before, sound_.size(),
                        picture_bytes_, static_cast<std::uint32_t>(waited.count()));
  // Frame n sits at n / rate seconds of the sound as a whole.
  sent_ends_ =
      SentEnds{.sound = first_frame_ + audio_frames_,
               .picture = video_started_ ? std::optional<std::uint64_t>((next_video_ * format_.sample_rate) /
                                                                        timing.frames_per_second())
                                         : std::nullopt};
  if (!sent_ages_.empty()) {
    video_->note_sent_ages(sent_ages_);
    sent_ages_.clear();
  }
  if (start_timeline::noting()) {
    start_timeline::note(std::format(
        "fragment {}: sound to {:.2f} s ({} bytes), picture +{} frames to {:.2f} s ({} bytes, {} "
        "left out), waited {} of "
        "{} ms for them",
        sequence_, static_cast<double>(audio_frames_) / static_cast<double>(format_.sample_rate),
        sound_.size(), video_written_ - written_before, timing.seconds_of(next_video_ - origin_frame),
        picture_bytes_, video_skipped_ - skipped_before, waited.count(), patience.count()));
  }
  fragment_starts_ = audio_frames_;
  blocks_.clear();
  fragment_frames_ = 0;
  sound_.clear();
  moved::add(moved::Stage::Fragment, out.size() - out_before);
}

}  // namespace foc::video
