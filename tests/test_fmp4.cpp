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
