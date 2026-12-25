// Fragmented MP4: the container a device can play while it is still arriving.
//
// A stream is one initialisation part (what is in it: the video's size and codec and
// the decoder's parameter sets; the audio's format) followed by fragments, each a
// small index plus the frames it describes. Nothing in a fragment refers forwards,
// so it can be sent the moment it is made, and the stream has no stated end.
//
// H.264 or HEVC video, and optionally FLAC audio as a second track: our own lossless frames,
// carried untouched. Windows' own writer does this for H.264 but refuses HEVC and
// cannot carry FLAC, so the packaging is ours. It only copies bytes and fills in
// index tables: no audio or video is processed here.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "core/video/codec.h"

namespace foc::video {

inline constexpr std::uint32_t kVideoTrackId = 1;
inline constexpr std::uint32_t kAudioTrackId = 2;

// The decoder's parameter sets, as found in front of a keyframe, without their
// start codes.
struct VideoParameters {
  Codec codec = Codec::H264;
  std::vector<std::byte> video;     // VPS (HEVC only)
  std::vector<std::byte> sequence;  // SPS
  std::vector<std::byte> picture;   // PPS

  [[nodiscard]] bool complete() const noexcept {
    return !sequence.empty() && !picture.empty() && (codec != Codec::Hevc || !video.empty());
  }
  // Emptied, the memory kept for the next sets read in.
  void clear() noexcept {
    video.clear();
    sequence.clear();
    picture.clear();
  }
  [[nodiscard]] bool operator==(const VideoParameters&) const = default;
};

struct VideoTrack {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  // Time units a second for this track; frame durations are given in these. 60000
  // gives 1000 units to a frame at 60 frames a second.
  std::uint32_t timescale = 0;
  VideoParameters parameters;
};

// A FLAC track. Its time units are samples: a block of 4096 samples lasts 4096.
struct AudioTrack {
  std::uint32_t sample_rate = 0;
  std::uint16_t channels = 0;
  std::uint16_t bits_per_sample = 0;
  // The stream description FLAC puts at the start of a file (STREAMINFO, 34 bytes).
  std::vector<std::byte> stream_info;
};

// One frame (video) or block (audio) inside a fragment.
struct FragmentSample {
  std::uint32_t bytes = 0;
  std::uint32_t duration = 0;  // in the track's time units
  bool key = false;            // a decoder can start here (every audio block is one)
};

// One track's share of a fragment.
struct TrackRun {
  std::uint32_t track = kVideoTrackId;
  // The time of its first sample, in the track's units, from the start of the stream.
  std::uint64_t decode_time = 0;
  std::span<const FragmentSample> samples;
  std::span<const std::byte> data;  // the samples one after another
};

// An encoder hands frames over with their units separated by start codes
// (00 00 01); MP4 wants each unit prefixed by its length instead, and the parameter
// sets kept apart. Appends the frame's picture units to `out` in MP4 form and, when
// `parameters` is given, stores any parameter sets found there (and the codec).
// Returns the number of bytes appended (0 if the frame held no picture).
std::size_t frame_for_mp4(Codec codec, std::span<const std::byte> frame, std::vector<std::byte>& out,
                          VideoParameters* parameters);
// The bytes frame_for_mp4 appends for `frame` (0: no picture in it), counted without
// writing them.
[[nodiscard]] std::size_t frame_for_mp4_bytes(Codec codec, std::span<const std::byte> frame) noexcept;

// The parameter sets in a frame as the encoder handed it over, read where they are:
// what frame_for_mp4 stores, without making the frame's MP4 copy (a keyframe at 2160p
// is most of a megabyte). Sets the codec; a set the frame lacks is left as it was.
void find_parameters(Codec codec, std::span<const std::byte> frame, VideoParameters& parameters);

// What an HEVC sequence parameter set (as the encoder made it, header included) says of
// its pictures' samples: the chroma format (1: 4:2:0) and the bits of brightness and of
// colour - what the stream's description repeats (hvcC). Empty if it could not be read.
struct SequenceFormat {
  std::uint32_t chroma = 1;
  std::uint32_t luma_bits = 8;
  std::uint32_t chroma_bits = 8;
  [[nodiscard]] bool operator==(const SequenceFormat&) const = default;
};
[[nodiscard]] std::optional<SequenceFormat> hevc_sequence_format(std::span<const std::byte> sequence);

// The stream description out of a FLAC stream header ("fLaC" + description), as
// FlacEncoder::stream_header() returns it. Empty if that is not what it was given.
[[nodiscard]] std::vector<std::byte> flac_stream_info(std::span<const std::byte> stream_header);

// The initialisation part: sent once, first. `audio` is the second track, if any.
[[nodiscard]] std::vector<std::byte> fmp4_initialisation(const VideoTrack& video,
                                                         const AudioTrack* audio = nullptr);

// Appends one fragment to `out`: one index covering every run (a run a track: two at
// most), then the runs' data in the same order. `sequence` counts fragments from 1.
void fmp4_fragment(std::vector<std::byte>& out, std::uint32_t sequence, std::span<const TrackRun> runs);

// The same in two steps, for data that is written straight into `out` instead of
// gathered first: appends the index and the head of the payload, for runs whose data
// the caller appends next, in the same order - each run's samples, as many bytes as
// `samples` says (`data` is not read). Returns the payload's bytes, to be appended.
std::size_t fmp4_fragment_head(std::vector<std::byte>& out, std::uint32_t sequence,
                               std::span<const TrackRun> runs);

// The same for video alone.
void fmp4_fragment(std::vector<std::byte>& out, std::uint32_t sequence, std::uint64_t decode_time,
                   std::span<const FragmentSample> samples, std::span<const std::byte> data);

}  // namespace foc::video
