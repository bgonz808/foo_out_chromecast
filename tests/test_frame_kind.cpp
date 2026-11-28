#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

#include "core/video/encode/frame_kind.h"
#include "testing.h"

namespace {

using foc::video::classify_frame;
using foc::video::Codec;
using foc::video::FrameKind;

std::vector<std::byte> bytes(std::initializer_list<unsigned> values) {
  std::vector<std::byte> result;
  for (const unsigned value : values) {
    result.push_back(static_cast<std::byte>(value));
  }
  return result;
}

// H.264: the unit type marks a starting point; otherwise the slice type, the second
// number in the slice header, says P, B or I. (The first number is 0, one "1" bit.)
FOC_TEST(frame_kind_reads_h264_slices) {
  FOC_CHECK(classify_frame(Codec::H264, bytes({0, 0, 1, 0x65, 0x88, 0x80})) == FrameKind::Key);
  FOC_CHECK(classify_frame(Codec::H264, bytes({0, 0, 1, 0x41, 0xC0})) == FrameKind::Predicted);      // type 0
  FOC_CHECK(classify_frame(Codec::H264, bytes({0, 0, 1, 0x41, 0x98})) == FrameKind::Predicted);      // type 5
  FOC_CHECK(classify_frame(Codec::H264, bytes({0, 0, 1, 0x01, 0xA0})) == FrameKind::Bidirectional);  // type 1
  FOC_CHECK(classify_frame(Codec::H264, bytes({0, 0, 1, 0x41, 0xB0})) == FrameKind::Intra);          // type 2
  FOC_CHECK(classify_frame(Codec::H264, bytes({0, 0, 1, 0x41, 0x88})) == FrameKind::Intra);          // type 7
}

// Parameter sets and other units in front of the picture are passed over, with
// three- or four-byte start codes.
FOC_TEST(frame_kind_skips_units_that_are_not_pictures) {
  const std::vector<std::byte> key_with_headers =
      bytes({0, 0, 0, 1, 0x67, 0x64, 0x00, 0x2A, 0, 0, 0, 1, 0x68, 0xEE, 0x3C, 0x80, 0, 0, 1, 0x65, 0x88});
  FOC_CHECK(classify_frame(Codec::H264, key_with_headers) == FrameKind::Key);
  const std::vector<std::byte> delimiter_then_b = bytes({0, 0, 0, 1, 0x09, 0x50, 0, 0, 0, 1, 0x01, 0xA0});
  FOC_CHECK(classify_frame(Codec::H264, delimiter_then_b) == FrameKind::Bidirectional);
}

// HEVC: unit types 16 to 21 are starting points; otherwise first-slice flag, a
// number, then the slice type (0 B, 1 P, 2 I).
FOC_TEST(frame_kind_reads_hevc_slices) {
  FOC_CHECK(classify_frame(Codec::Hevc, bytes({0, 0, 1, 0x26, 0x01, 0xAF})) == FrameKind::Key);  // type 19
  FOC_CHECK(classify_frame(Codec::Hevc, bytes({0, 0, 1, 0x2A, 0x01, 0xAF})) == FrameKind::Key);  // type 21
  FOC_CHECK(classify_frame(Codec::Hevc, bytes({0, 0, 1, 0x02, 0x01, 0xE0})) == FrameKind::Bidirectional);
  FOC_CHECK(classify_frame(Codec::Hevc, bytes({0, 0, 1, 0x02, 0x01, 0xD0})) == FrameKind::Predicted);
  FOC_CHECK(classify_frame(Codec::Hevc, bytes({0, 0, 1, 0x02, 0x01, 0xD8})) == FrameKind::Intra);
  // Parameter sets (types 32 to 34) in front of a starting point.
  const std::vector<std::byte> with_headers =
      bytes({0, 0, 0, 1, 0x40, 0x01, 0x0C, 0, 0, 0, 1,    0x42, 0x01, 0x01,
             0, 0, 0, 1, 0x44, 0x01, 0xC0, 0, 0, 1, 0x26, 0x01, 0xAF});
  FOC_CHECK(classify_frame(Codec::Hevc, with_headers) == FrameKind::Key);
}

// Anything that is not a recognisable picture reads as unknown, and nothing is read
// past the end.
FOC_TEST(frame_kind_survives_rubbish) {
  FOC_CHECK(classify_frame(Codec::H264, std::span<const std::byte>()) == FrameKind::Unknown);
  FOC_CHECK(classify_frame(Codec::H264, bytes({1, 2, 3, 4, 5})) == FrameKind::Unknown);  // no start code
  FOC_CHECK(classify_frame(Codec::H264, bytes({0, 0, 1})) == FrameKind::Unknown);        // nothing after it
  FOC_CHECK(classify_frame(Codec::H264, bytes({0, 0, 1, 0x41})) == FrameKind::Unknown);  // header cut off
  FOC_CHECK(classify_frame(Codec::Hevc, bytes({0, 0, 1, 0x02})) == FrameKind::Unknown);
  FOC_CHECK(classify_frame(Codec::Hevc, bytes({0, 0, 1, 0x02, 0x01})) == FrameKind::Unknown);
  FOC_CHECK(classify_frame(Codec::H264, bytes({0, 0, 1, 0x41, 0x00, 0x00, 0x00})) ==
            FrameKind::Unknown);  // all zeros
  // An escape byte inside the header is taken out before the bits are read: with it
  // removed this is first number 0? no - zeros then a one far along; still no crash.
  FOC_CHECK(classify_frame(Codec::H264, bytes({0, 0, 1, 0x41, 0x00, 0x00, 0x03, 0x01})) != FrameKind::Key);
}

}  // namespace
