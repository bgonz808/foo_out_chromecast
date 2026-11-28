#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/video/fmp4.h"
#include "testing.h"

namespace {

using foc::video::fmp4_fragment;
using foc::video::fmp4_initialisation;
using foc::video::FragmentSample;
using foc::video::h264_frame_for_mp4;
using foc::video::H264Parameters;
using foc::video::VideoTrack;

std::vector<std::byte> bytes(std::initializer_list<unsigned> values) {
  std::vector<std::byte> result;
  for (const unsigned value : values) {
    result.push_back(static_cast<std::byte>(value));
  }
  return result;
}

std::uint32_t u32_at(std::span<const std::byte> data, std::size_t at) {
  std::uint32_t value = 0;
  for (std::size_t index = 0; index < 4; ++index) {
    value = (value << 8U) | std::to_integer<std::uint32_t>(data[at + index]);
  }
  return value;
}

std::string type_at(std::span<const std::byte> data, std::size_t at) {
  std::string type;
  for (std::size_t index = 0; index < 4; ++index) {
    type.push_back(static_cast<char>(std::to_integer<unsigned char>(data[at + index])));
  }
  return type;
}

// Where a box of this type starts inside `data`, at or after `from` (searching
// every level), or npos.
std::size_t find_box(std::span<const std::byte> data, std::string_view type, std::size_t from = 0) {
  for (std::size_t at = from; at + 8 <= data.size(); ++at) {
    if (type_at(data, at + 4) == type) {
      return at;
    }
  }
  return std::string::npos;
}

// Start codes become four-byte lengths; parameter sets and delimiters are taken out
// of the frame and the parameter sets kept; four-byte start codes leave no stray
// zero on the unit before them.
FOC_TEST(fmp4_turns_start_codes_into_lengths) {
  const std::vector<std::byte> key = bytes({0, 0, 0, 1,    0x09, 0x10,                    // delimiter
                                            0, 0, 0, 1,    0x67, 0x64, 0x00, 0x2A, 0xAC,  // sequence set
                                            0, 0, 0, 1,    0x68, 0xEE, 0x3C,              // picture set
                                            0, 0, 1, 0x65, 0x88, 0x84, 0x21});            // the picture
  std::vector<std::byte> out;
  H264Parameters parameters;
  FOC_CHECK(h264_frame_for_mp4(key, out, &parameters) == 8);
  FOC_CHECK(out == bytes({0, 0, 0, 4, 0x65, 0x88, 0x84, 0x21}));
  FOC_CHECK(parameters.sequence == bytes({0x67, 0x64, 0x00, 0x2A, 0xAC}));
  FOC_CHECK(parameters.picture == bytes({0x68, 0xEE, 0x3C}));
  FOC_CHECK(parameters.complete());

  // A second frame is appended after the first; two picture units stay two.
  const std::vector<std::byte> two_slices = bytes({0, 0, 1, 0x41, 0x9A, 0, 0, 1, 0x41, 0x9B, 0x01});
  FOC_CHECK(h264_frame_for_mp4(two_slices, out, nullptr) == 13);
  FOC_CHECK(out.size() == 21);
  FOC_CHECK(u32_at(out, 8) == 2 && u32_at(out, 14) == 3);

  // Nothing recognisable: nothing appended.
  std::vector<std::byte> none;
  FOC_CHECK(h264_frame_for_mp4(bytes({1, 2, 3}), none, nullptr) == 0);
  FOC_CHECK(none.empty());
}

// The initialisation part is a file-type box followed by one movie box that says
// what the track is, carries the parameter sets, and announces fragments.
FOC_TEST(fmp4_initialisation_describes_the_track) {
  VideoTrack track;
  track.width = 1920;
  track.height = 1080;
  track.timescale = 60000;
  track.parameters.sequence = bytes({0x67, 0x64, 0x00, 0x2A, 0xAC});
  track.parameters.picture = bytes({0x68, 0xEE, 0x3C});
  const std::vector<std::byte> init = fmp4_initialisation(track);

  FOC_CHECK(type_at(init, 4) == "ftyp");
  const std::size_t movie = u32_at(init, 0);
  FOC_CHECK(type_at(init, movie + 4) == "moov");
  FOC_CHECK(movie + u32_at(init, movie) == init.size());  // the two boxes are the whole part

  for (const std::string_view needed : {"mvhd", "trak", "tkhd", "mdia", "mdhd", "hdlr", "minf", "vmhd",
                                        "dinf", "stbl", "stsd", "avc1", "avcC", "mvex", "trex"}) {
    FOC_CHECK(find_box(init, needed) != std::string::npos);
  }
  // The decoder configuration: version 1, then profile 0x64, compatibility 0, level 0x2A.
  const std::size_t configuration = find_box(init, "avcC");
  FOC_CHECK(u32_at(init, configuration + 8) == 0x0164002A);
  // The media header carries the timescale.
  const std::size_t media_header = find_box(init, "mdhd");
  FOC_CHECK(u32_at(init, media_header + 20) == 60000);
  // The sample entry carries the picture size.
  // (The file-type box lists "avc1" as a brand too: look after the description table.)
  const std::size_t entry = find_box(init, "avc1", find_box(init, "stsd"));
  FOC_CHECK(u32_at(init, entry + 32) == ((1920U << 16U) | 1080U));
}

// A fragment is an index box and a data box. The index gives the sequence number,
// the time of the first frame, and each frame's duration, size and whether a decoder
// can start there; its data offset points at the first frame.
FOC_TEST(fmp4_fragment_indexes_its_frames) {
  const std::vector<std::byte> data = bytes({0, 0, 0, 3, 0x65, 1, 2, 0, 0, 0, 2, 0x41, 3});
  const std::array<FragmentSample, 2> samples{FragmentSample{.bytes = 7, .duration = 1000, .key = true},
                                              FragmentSample{.bytes = 6, .duration = 1000, .key = false}};
  std::vector<std::byte> out = bytes({0xAA});  // appended after whatever is there
  fmp4_fragment(out, 5, 120000, samples, data);

  const std::span<const std::byte> fragment = std::span<const std::byte>(out).subspan(1);
  FOC_CHECK(type_at(fragment, 4) == "moof");
  const std::size_t index_size = u32_at(fragment, 0);
  FOC_CHECK(type_at(fragment, index_size + 4) == "mdat");
  FOC_CHECK(u32_at(fragment, index_size) == 8 + data.size());
  FOC_CHECK(index_size + 8 + data.size() == fragment.size());

  const std::size_t header = find_box(fragment, "mfhd");
  FOC_CHECK(u32_at(fragment, header + 12) == 5);
  const std::size_t time = find_box(fragment, "tfdt");
  FOC_CHECK(u32_at(fragment, time + 8) == 0x01000000);  // version 1: a 64-bit time
  FOC_CHECK(u32_at(fragment, time + 12) == 0 && u32_at(fragment, time + 16) == 120000);

  const std::size_t run = find_box(fragment, "trun");
  FOC_CHECK(u32_at(fragment, run + 12) == 2);  // two frames
  // The offset lands on the first byte of the frames, just past the data box's header.
  const std::size_t offset = u32_at(fragment, run + 16);
  FOC_CHECK(offset == index_size + 8);
  FOC_CHECK(fragment[offset + 4] == std::byte{0x65});
  FOC_CHECK(u32_at(fragment, run + 20) == 1000 && u32_at(fragment, run + 24) == 7);
  FOC_CHECK(u32_at(fragment, run + 28) == 0x02000000);  // a starting point
  FOC_CHECK(u32_at(fragment, run + 32) == 1000 && u32_at(fragment, run + 36) == 6);
  FOC_CHECK(u32_at(fragment, run + 40) == 0x01010000);  // depends on others
}

}  // namespace
