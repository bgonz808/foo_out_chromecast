// Fragmented MP4: the container a device can play while it is still arriving.
//
// A stream is one initialisation part (what the video is: size, codec, the decoder's
// parameter sets) followed by fragments, each a small index plus the frames it
// describes. Nothing in a fragment refers forwards, so it can be sent the moment it
// is made, and the stream has no stated end.
//
// H.264 video only, for now. Windows' own writer does this for H.264 but refuses
// HEVC and cannot interleave our lossless audio, so the packaging is ours.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace foc::video {

// The decoder's parameter sets, as found in front of a keyframe, without their
// start codes.
struct H264Parameters {
  std::vector<std::byte> sequence;  // SPS
  std::vector<std::byte> picture;   // PPS

  [[nodiscard]] bool complete() const noexcept { return !sequence.empty() && !picture.empty(); }
};

struct VideoTrack {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  // Time units a second for this track; frame durations are given in these. 60000
  // gives 1000 units to a frame at 60 frames a second.
  std::uint32_t timescale = 0;
  H264Parameters parameters;
};

// One frame inside a fragment.
struct FragmentSample {
  std::uint32_t bytes = 0;
  std::uint32_t duration = 0;  // in the track's time units
  bool key = false;            // a decoder can start here
};

// An encoder hands frames over with their units separated by start codes
// (00 00 01); MP4 wants each unit prefixed by its length instead, and the parameter
// sets kept apart. Appends the frame's picture units to `out` in MP4 form and, when
// `parameters` is given, stores any parameter sets found there. Returns the number
// of bytes appended (0 if the frame held no picture).
std::size_t h264_frame_for_mp4(std::span<const std::byte> frame, std::vector<std::byte>& out,
                               H264Parameters* parameters);

// The initialisation part: sent once, first.
[[nodiscard]] std::vector<std::byte> fmp4_initialisation(const VideoTrack& track);

// Appends one fragment to `out`. `sequence` counts fragments from 1; `decode_time`
// is the time of its first frame, in the track's units, from the start of the
// stream; `data` is the frames one after another in MP4 form, `samples` their sizes
// and durations.
void fmp4_fragment(std::vector<std::byte>& out, std::uint32_t sequence, std::uint64_t decode_time,
                   std::span<const FragmentSample> samples, std::span<const std::byte> data);

}  // namespace foc::video
