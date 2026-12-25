#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/diagnostics/own_heap.h"
#include "core/video/package/fmp4.h"
#include "testing.h"

namespace {

using foc::video::fmp4_fragment;
using foc::video::fmp4_initialisation;
using foc::video::FragmentSample;
using foc::video::frame_for_mp4;
using foc::video::VideoParameters;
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
  VideoParameters parameters;
  FOC_CHECK(frame_for_mp4(foc::video::Codec::H264, key, out, &parameters) == 8);
  FOC_CHECK(out == bytes({0, 0, 0, 4, 0x65, 0x88, 0x84, 0x21}));
  FOC_CHECK(parameters.sequence == bytes({0x67, 0x64, 0x00, 0x2A, 0xAC}));
  FOC_CHECK(parameters.picture == bytes({0x68, 0xEE, 0x3C}));
  FOC_CHECK(parameters.complete());

  // A second frame is appended after the first; two picture units stay two.
  const std::vector<std::byte> two_slices = bytes({0, 0, 1, 0x41, 0x9A, 0, 0, 1, 0x41, 0x9B, 0x01});
  FOC_CHECK(frame_for_mp4(foc::video::Codec::H264, two_slices, out, nullptr) == 13);
  FOC_CHECK(out.size() == 21);
  FOC_CHECK(u32_at(out, 8) == 2 && u32_at(out, 14) == 3);

  // Nothing recognisable: nothing appended.
  std::vector<std::byte> none;
  FOC_CHECK(frame_for_mp4(foc::video::Codec::H264, bytes({1, 2, 3}), none, nullptr) == 0);
  FOC_CHECK(none.empty());
}

// The parameter sets read where they are find what the full conversion finds - and,
// for a keyframe of any size, allocate only the sets themselves (the conversion made a
// copy of the whole frame, ~880 KB at 2160p, twice a keyframe, only to throw it away).
FOC_TEST(fmp4_finds_parameters_without_a_copy) {
  std::vector<std::byte> key = bytes({0, 0, 0, 1,   0x67, 0x64, 0x00, 0x2A, 0xAC,  // sequence set
                                      0, 0, 0, 1,   0x68, 0xEE, 0x3C,              // picture set
                                      0, 0, 1, 0x65});                             // the picture...
  key.resize(key.size() + 900'000, std::byte{0x5A});                               // ...large
  VideoParameters converted;
  std::vector<std::byte> unused;
  (void)frame_for_mp4(foc::video::Codec::H264, key, unused, &converted);
  VideoParameters found;
  const std::uint64_t before = foc::own_heap::figures().allocations;
  const std::int64_t held = foc::own_heap::figures().bytes;
  foc::video::find_parameters(foc::video::Codec::H264, key, found);
  FOC_CHECK(foc::own_heap::figures().allocations - before == 2);  // the two sets
  FOC_CHECK(foc::own_heap::figures().bytes - held < 1024);
  FOC_CHECK(found.complete() && found.codec == foc::video::Codec::H264);
  FOC_CHECK(found.sequence == converted.sequence && found.picture == converted.picture);

  // HEVC: three sets, the same as converted.
  const std::vector<std::byte> hevc = bytes({0, 0, 1, 0x40, 0x01, 0x0C,  // video set (type 32)
                                             0, 0, 1, 0x42, 0x01, 0x01,  // sequence set (33)
                                             0, 0, 1, 0x44, 0x01, 0xC1,  // picture set (34)
                                             0, 0, 1, 0x26, 0x01, 0xAF});
  VideoParameters hevc_converted;
  (void)frame_for_mp4(foc::video::Codec::Hevc, hevc, unused, &hevc_converted);
  VideoParameters hevc_found;
  foc::video::find_parameters(foc::video::Codec::Hevc, hevc, hevc_found);
  FOC_CHECK(hevc_found.video == hevc_converted.video && hevc_found.sequence == hevc_converted.sequence &&
            hevc_found.picture == hevc_converted.picture && !hevc_found.video.empty());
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

// An HEVC sequence set written field by field (H.265 7.3.2.2), escapes inserted as an
// encoder inserts them: what hevc_sequence_format reads back.
struct SequenceFields {
  std::uint32_t sub_layers = 0;  // sps_max_sub_layers_minus1
  bool sub_layer_profile = false;
  std::uint32_t profile = 1;  // Main 1, Main10 2
  std::uint32_t chroma = 1;
  std::uint32_t width = 1920;
  std::uint32_t height = 1080;
  bool window = false;  // a conformance window (1080 coded as 1088 is cut so)
  std::uint32_t luma_bits = 8;
  std::uint32_t chroma_bits = 8;
};

class BitWriter {
 public:
  void put(std::uint32_t value, std::uint32_t count) {
    for (std::uint32_t bit = count; bit > 0; --bit) {
      current_ = static_cast<std::uint8_t>((static_cast<std::uint32_t>(current_) << 1U) |
                                           ((value >> (bit - 1)) & 1U));
      if (++filled_ == 8) {
        bytes_.push_back(current_);
        current_ = 0;
        filled_ = 0;
      }
    }
  }
  void number(std::uint32_t value) {
    const std::uint32_t plus = value + 1;
    std::uint32_t length = 0;
    while ((plus >> length) > 1) {
      ++length;
    }
    put(0, length);
    put(plus, length + 1);
  }
  // Ends the unit (a stop bit, zeros to the byte), escaped: a 0 0 then 0-3 gets a 3 between.
  std::vector<std::byte> unit(std::initializer_list<unsigned> header) {
    put(1, 1);
    while (filled_ != 0) {
      put(0, 1);
    }
    std::vector<std::byte> out = bytes(header);
    std::size_t zeros = 0;
    for (const std::uint8_t value : bytes_) {
      if (zeros >= 2 && value <= 3) {
        out.push_back(std::byte{3});
        zeros = 0;
      }
      zeros = value == 0 ? zeros + 1 : 0;
      out.push_back(static_cast<std::byte>(value));
    }
    return out;
  }

 private:
  std::vector<std::uint8_t> bytes_;
  std::uint8_t current_ = 0;
  std::uint32_t filled_ = 0;
};

std::vector<std::byte> sequence_set(const SequenceFields& fields) {
  BitWriter bits;
  bits.put(0, 4);  // the video set's id
  bits.put(fields.sub_layers, 3);
  bits.put(1, 1);
  bits.put(fields.profile, 8);                                    // space 0, tier 0, profile
  bits.put(fields.profile == 2 ? 0x20000000U : 0x60000000U, 32);  // flags 1-2 (Main) or 2 (Main10)
  bits.put(0x9000, 16);  // progressive, frame only (48 constraint bits: zeros after)
  bits.put(0, 32);
  bits.put(153, 8);  // level 5.1
  for (std::uint32_t layer = 0; layer < fields.sub_layers; ++layer) {
    bits.put(fields.sub_layer_profile ? 1U : 0U, 1);
    bits.put(1, 1);  // its level present
  }
  if (fields.sub_layers > 0) {
    bits.put(0, (8 - fields.sub_layers) * 2);
  }
  for (std::uint32_t layer = 0; layer < fields.sub_layers; ++layer) {
    if (fields.sub_layer_profile) {
      bits.put(fields.profile, 8);
      bits.put(0, 32);
      bits.put(0, 32);
      bits.put(0, 16);
    }
    bits.put(150, 8);
  }
  bits.number(0);  // the sequence set's id
  bits.number(fields.chroma);
  if (fields.chroma == 3) {
    bits.put(0, 1);
  }
  bits.number(fields.width);
  bits.number(fields.height);
  bits.put(fields.window ? 1U : 0U, 1);
  if (fields.window) {
    for (const std::uint32_t side : {0U, 0U, 0U, 4U}) {
      bits.number(side);
    }
  }
  bits.number(fields.luma_bits - 8);
  bits.number(fields.chroma_bits - 8);
  bits.number(4);  // log2_max_pic_order_cnt_lsb_minus4: more follows, unread
  return bits.unit({0x42, 0x01});
}

// The bits of a sequence set's samples, read past its escapes and optional parts; the
// description (hvcC) says what it says - Main10's 10 bits from the set, not from a setting.
FOC_TEST(fmp4_reads_an_hevc_sequence_sets_bit_depth) {
  using foc::video::hevc_sequence_format;
  using foc::video::SequenceFormat;
  const std::vector<std::byte> main = sequence_set(SequenceFields{});
  FOC_CHECK(hevc_sequence_format(main) == (SequenceFormat{.chroma = 1, .luma_bits = 8, .chroma_bits = 8}));
  const SequenceFields ten{.profile = 2, .height = 1088, .window = true, .luma_bits = 10, .chroma_bits = 10};
  const std::vector<std::byte> main10 = sequence_set(ten);
  FOC_CHECK(hevc_sequence_format(main10) ==
            (SequenceFormat{.chroma = 1, .luma_bits = 10, .chroma_bits = 10}));
  // (The constraint bytes' zeros come in threes and more: escapes were inserted, and read past.)
  FOC_CHECK(main10.size() > 2 && std::ranges::count(std::span(main10).subspan(2), std::byte{3}) > 0);
  SequenceFields layered = ten;
  layered.sub_layers = 2;
  layered.sub_layer_profile = true;
  FOC_CHECK(hevc_sequence_format(sequence_set(layered)) ==
            (SequenceFormat{.chroma = 1, .luma_bits = 10, .chroma_bits = 10}));
  // Cut short, or not a set: nothing.
  FOC_CHECK(!hevc_sequence_format(std::span(main10).first(12)).has_value());
  FOC_CHECK(!hevc_sequence_format(bytes({0x42})).has_value());

  // The description: 4:2:0, 10 bits each, after the profile (version, 12 bytes of profile,
  // segmentation 2, parallelism 1).
  VideoTrack track;
  track.width = 1920;
  track.height = 1080;
  track.timescale = 60000;
  track.parameters.codec = foc::video::Codec::Hevc;
  track.parameters.video = bytes({0x40, 0x01, 0x0C});
  track.parameters.sequence = main10;
  track.parameters.picture = bytes({0x44, 0x01, 0xC1});
  const std::vector<std::byte> init = fmp4_initialisation(track);
  const std::size_t configuration = find_box(init, "hvcC");
  FOC_CHECK(configuration != std::string::npos);
  constexpr std::size_t kPayload = 8;
  FOC_CHECK(std::to_integer<unsigned>(init.at(configuration + kPayload + 1)) == 2U);  // Main10
  FOC_CHECK(std::to_integer<unsigned>(init.at(configuration + kPayload + 16)) == 0xFDU);
  FOC_CHECK(std::to_integer<unsigned>(init.at(configuration + kPayload + 17)) == 0xFAU);
  FOC_CHECK(std::to_integer<unsigned>(init.at(configuration + kPayload + 18)) == 0xFAU);
  track.parameters.sequence = main;
  const std::vector<std::byte> eight = fmp4_initialisation(track);
  const std::size_t eight_at = find_box(eight, "hvcC");
  FOC_CHECK(std::to_integer<unsigned>(eight.at(eight_at + kPayload + 17)) == 0xF8U);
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

// FLAC's stream description is taken out of the stream header our encoder writes;
// anything else gives nothing.
FOC_TEST(fmp4_finds_the_flac_stream_description) {
  std::vector<std::byte> header = bytes({'f', 'L', 'a', 'C', 0x80, 0, 0, 34});
  for (unsigned index = 0; index < 34; ++index) {
    header.push_back(static_cast<std::byte>(index + 1));
  }
  const std::vector<std::byte> info = foc::video::flac_stream_info(header);
  FOC_CHECK(info.size() == 34);
  FOC_CHECK(info.front() == std::byte{1} && info.back() == std::byte{34});

  FOC_CHECK(foc::video::flac_stream_info(bytes({'f', 'L', 'a', 'C', 0x80, 0, 0, 34})).empty());  // cut short
  header.at(0) = std::byte{'x'};
  FOC_CHECK(foc::video::flac_stream_info(header).empty());  // not FLAC
  header.at(0) = std::byte{'f'};
  header.at(4) = std::byte{0x84};  // some other kind of block first
  FOC_CHECK(foc::video::flac_stream_info(header).empty());
}

// With an audio track the initialisation part describes two tracks: the second is
// sound, timed in samples, described as FLAC with its stream description inside.
FOC_TEST(fmp4_initialisation_describes_a_flac_track) {
  VideoTrack video;
  video.width = 1920;
  video.height = 1080;
  video.timescale = 60000;
  video.parameters.sequence = bytes({0x67, 0x64, 0x00, 0x2A, 0xAC});
  video.parameters.picture = bytes({0x68, 0xEE, 0x3C});
  foc::video::AudioTrack audio;
  audio.sample_rate = 44100;
  audio.channels = 2;
  audio.bits_per_sample = 16;
  for (unsigned index = 0; index < 34; ++index) {
    audio.stream_info.push_back(static_cast<std::byte>(0xA0 + index));
  }
  const std::vector<std::byte> init = fmp4_initialisation(video, &audio);
  const std::vector<std::byte> video_only = fmp4_initialisation(video);
  FOC_CHECK(init.size() > video_only.size());
  FOC_CHECK(find_box(video_only, "fLaC") == std::string::npos);

  for (const std::string_view needed : {"smhd", "fLaC", "dfLa"}) {
    FOC_CHECK(find_box(init, needed) != std::string::npos);
  }
  // Two tracks, two sets of fragment defaults; the movie header names track 3 as the
  // next free one.
  const std::size_t first_track = find_box(init, "trak");
  FOC_CHECK(find_box(init, "trak", first_track + 8) != std::string::npos);
  const std::size_t first_defaults = find_box(init, "trex");
  const std::size_t second_defaults = find_box(init, "trex", first_defaults + 8);
  FOC_CHECK(second_defaults != std::string::npos);
  FOC_CHECK(u32_at(init, first_defaults + 12) == 1 && u32_at(init, second_defaults + 12) == 2);
  const std::size_t movie_header = find_box(init, "mvhd");
  FOC_CHECK(u32_at(init, movie_header + u32_at(init, movie_header) - 4) == 3);

  // The sound description: channels, bits, the rate as a 16.16 number.
  const std::size_t entry = find_box(init, "fLaC");
  FOC_CHECK(u32_at(init, entry + 24) == ((2U << 16U) | 16U));
  FOC_CHECK(u32_at(init, entry + 32) == (44100U << 16U));
  // Inside it: "last block, stream description", its 24-bit length, then the bytes.
  const std::size_t specific = find_box(init, "dfLa");
  FOC_CHECK(u32_at(init, specific + 12) == 0x80000022);
  FOC_CHECK(init[specific + 16] == std::byte{0xA0} && init[specific + 16 + 33] == std::byte{0xA0 + 33});
  // The second track's media is timed in samples.
  const std::size_t second_media = find_box(init, "mdhd", find_box(init, "mdhd") + 8);
  FOC_CHECK(u32_at(init, second_media + 20) == 44100);
}

// A fragment with video and audio has one index for both; each run's offset points
// at its own data, the audio's right after the video's.
FOC_TEST(fmp4_fragment_carries_two_tracks) {
  const std::vector<std::byte> picture = bytes({0, 0, 0, 3, 0x65, 1, 2});
  const std::vector<std::byte> sound = bytes({0xFF, 0xF8, 9, 9, 9, 0xFF, 0xF8, 8, 8});
  const std::array<FragmentSample, 1> frames{FragmentSample{.bytes = 7, .duration = 1000, .key = true}};
  const std::array<FragmentSample, 2> blocks{FragmentSample{.bytes = 5, .duration = 4096, .key = true},
                                             FragmentSample{.bytes = 4, .duration = 4096, .key = true}};
  const std::array<foc::video::TrackRun, 2> runs{
      foc::video::TrackRun{
          .track = foc::video::kVideoTrackId, .decode_time = 0, .samples = frames, .data = picture},
      foc::video::TrackRun{
          .track = foc::video::kAudioTrackId, .decode_time = 8192, .samples = blocks, .data = sound}};
  std::vector<std::byte> out;
  fmp4_fragment(out, 1, runs);

  const std::size_t index_size = u32_at(out, 0);
  FOC_CHECK(type_at(out, index_size + 4) == "mdat");
  FOC_CHECK(u32_at(out, index_size) == 8 + picture.size() + sound.size());

  const std::size_t video_run = find_box(out, "trun");
  const std::size_t audio_run = find_box(out, "trun", video_run + 8);
  FOC_CHECK(audio_run != std::string::npos);
  const std::size_t video_offset = u32_at(out, video_run + 16);
  const std::size_t audio_offset = u32_at(out, audio_run + 16);
  FOC_CHECK(video_offset == index_size + 8);
  FOC_CHECK(audio_offset == video_offset + picture.size());
  FOC_CHECK(out[audio_offset] == std::byte{0xFF} && out[audio_offset + 2] == std::byte{9});

  // The audio run: its own track number and start time, two blocks, both starting points.
  const std::size_t video_track = find_box(out, "tfhd");
  const std::size_t audio_track = find_box(out, "tfhd", video_track + 8);
  FOC_CHECK(u32_at(out, video_track + 12) == 1 && u32_at(out, audio_track + 12) == 2);
  const std::size_t audio_time = find_box(out, "tfdt", find_box(out, "tfdt") + 8);
  FOC_CHECK(u32_at(out, audio_time + 16) == 8192);
  FOC_CHECK(u32_at(out, audio_run + 12) == 2);
  FOC_CHECK(u32_at(out, audio_run + 20) == 4096 && u32_at(out, audio_run + 24) == 5);
  FOC_CHECK(u32_at(out, audio_run + 28) == 0x02000000 && u32_at(out, audio_run + 40) == 0x02000000);
}

}  // namespace

namespace {

// Written in two steps - the index and payload head first, the frames straight after
// in MP4 form - a fragment is byte for byte the one gathered first and written whole;
// and a frame's MP4 bytes are known before they are written.
FOC_TEST(fmp4_fragment_written_straight_is_the_same) {
  const std::vector<std::byte> key = bytes({0, 0, 0, 1,    0x67, 0x64, 0x00, 0x2A, 0, 0, 1, 0x68, 0xEE, 0x3C,
                                            0, 0, 1, 0x65, 0x11, 0x22, 0x33, 0,    0, 0, 1, 0x65, 0x44});
  const std::vector<std::byte> later = bytes({0, 0, 0, 1, 0x09, 0xF0, 0, 0, 1, 0x41, 0x44, 0x55, 0x66});
  const std::vector<std::byte> hevc = bytes({0, 0, 0, 1,    0x40, 0x01, 0x0C, 0, 0, 1,    0x42, 0x01, 0x01,
                                             0, 0, 1, 0x44, 0x01, 0xC1, 0,    0, 1, 0x26, 0x01, 0xAF, 0x09});
  std::vector<std::byte> gathered;
  std::array<FragmentSample, 2> frames{};
  for (std::size_t index = 0; index < 2; ++index) {
    const std::vector<std::byte>& frame = index == 0 ? key : later;
    const std::size_t counted = foc::video::frame_for_mp4_bytes(foc::video::Codec::H264, frame);
    const std::size_t written = frame_for_mp4(foc::video::Codec::H264, frame, gathered, nullptr);
    FOC_CHECK(counted == written && written != 0);
    frames.at(index) =
        FragmentSample{.bytes = static_cast<std::uint32_t>(written), .duration = 1000, .key = index == 0};
  }
  std::vector<std::byte> unused;
  FOC_CHECK(foc::video::frame_for_mp4_bytes(foc::video::Codec::Hevc, hevc) ==
            frame_for_mp4(foc::video::Codec::Hevc, hevc, unused, nullptr));
  FOC_CHECK(foc::video::frame_for_mp4_bytes(foc::video::Codec::H264, bytes({1, 2, 3})) == 0);

  const std::vector<std::byte> sound = bytes({0xFF, 0xF8, 9, 9, 9, 0xFF, 0xF8, 8, 8});
  const std::array<FragmentSample, 2> blocks{FragmentSample{.bytes = 5, .duration = 4096, .key = true},
                                             FragmentSample{.bytes = 4, .duration = 4096, .key = true}};
  std::array<foc::video::TrackRun, 2> runs{
      foc::video::TrackRun{
          .track = foc::video::kVideoTrackId, .decode_time = 0, .samples = frames, .data = gathered},
      foc::video::TrackRun{
          .track = foc::video::kAudioTrackId, .decode_time = 8192, .samples = blocks, .data = sound}};
  std::vector<std::byte> whole;
  fmp4_fragment(whole, 3, runs);

  runs.at(0).data = {};  // not read
  std::vector<std::byte> straight;
  const std::size_t payload = foc::video::fmp4_fragment_head(straight, 3, runs);
  FOC_CHECK(payload == gathered.size() + sound.size());
  (void)frame_for_mp4(foc::video::Codec::H264, key, straight, nullptr);
  (void)frame_for_mp4(foc::video::Codec::H264, later, straight, nullptr);
  straight.insert(straight.end(), sound.begin(), sound.end());
  FOC_CHECK(straight == whole);
}

}  // namespace
