#include "fmp4.h"

#include "core/attributes.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace foc::video {
namespace {

constexpr unsigned kBitsPerByte = 8;
constexpr std::uint32_t kByteMask = 0xFF;

// Builds the nested, length-prefixed boxes an MP4 is made of. Numbers are
// big-endian. open() starts a box and close() fills in its length once its content
// is known.
class Boxes {
 public:
  explicit Boxes(std::vector<std::byte>& out FOC_LIFETIMEBOUND) noexcept : out_(&out) {}

  void u8(std::uint32_t value) { out_->push_back(static_cast<std::byte>(value & kByteMask)); }
  void u16(std::uint32_t value) {
    u8(value >> kBitsPerByte);
    u8(value);
  }
  void u24(std::uint32_t value) {
    constexpr unsigned kTwoBytes = 16;
    u8(value >> kTwoBytes);
    u16(value);
  }
  void u32(std::uint32_t value) {
    constexpr unsigned kHalf = 16;
    u16(value >> kHalf);
    u16(value);
  }
  void u64(std::uint64_t value) {
    constexpr unsigned kHalf = 32;
    u32(static_cast<std::uint32_t>(value >> kHalf));
    u32(static_cast<std::uint32_t>(value & UINT32_MAX));
  }
  void zeros(std::size_t count) { out_->insert(out_->end(), count, std::byte{0}); }
  void text(std::string_view characters) {
    for (const char character : characters) {
      out_->push_back(static_cast<std::byte>(character));
    }
  }
  void bytes(std::span<const std::byte> data) { out_->insert(out_->end(), data.begin(), data.end()); }

  // Starts a box of the given four-letter type; returns where it began.
  [[nodiscard]] std::size_t open(std::string_view type) {
    const std::size_t start = out_->size();
    u32(0);
    text(type);
    return start;
  }
  // A box that begins with a version byte and three flag bytes.
  [[nodiscard]] std::size_t open(std::string_view type, std::uint32_t version, std::uint32_t flags) {
    constexpr unsigned kVersionShift = 24;
    const std::size_t start = open(type);
    u32((version << kVersionShift) | flags);
    return start;
  }
  void close(std::size_t start) { put_u32(start, static_cast<std::uint32_t>(out_->size() - start)); }

  void put_u32(std::size_t at, std::uint32_t value) {
    constexpr std::array<unsigned, 4> kShifts{24, 16, 8, 0};
    for (std::size_t index = 0; index < kShifts.size(); ++index) {
      out_->at(at + index) = static_cast<std::byte>((value >> kShifts.at(index)) & kByteMask);
    }
  }
  [[nodiscard]] std::size_t position() const noexcept { return out_->size(); }

 private:
  std::vector<std::byte>* out_;
};

constexpr std::uint32_t kFixedOne = 0x00010000;  // 1.0 in 16.16 fixed point
constexpr std::size_t kThreeWords = 12;          // three unused 32-bit fields
constexpr std::uint32_t kFullVolume = 0x0100;    // 1.0 in 8.8 fixed point
constexpr unsigned kWholePart = 16;              // shift for the whole part of 16.16
constexpr std::size_t kStreamInfoBytes = 34;

// The identity transformation every header carries.
void unity_matrix(Boxes& box) {
  constexpr std::uint32_t kLastOne = 0x40000000;  // 1.0 in 2.30 fixed point
  box.u32(kFixedOne);
  box.zeros(kThreeWords);
  box.u32(kFixedOne);
  box.zeros(kThreeWords);
  box.u32(kLastOne);
}

// What the H.264 decoder needs before the first frame: profile, level, parameter sets.
void h264_configuration(Boxes& box, const H264Parameters& parameters) {
  constexpr std::uint32_t kFourByteLengths = 0xFF;  // 6 reserved bits set, length size 4
  constexpr std::uint32_t kOneSequenceSet = 0xE1;   // 3 reserved bits set, count 1
  constexpr std::size_t kProfileBytes = 3;          // profile, compatibility, level follow the unit header
  const std::size_t start = box.open("avcC");
  box.u8(1);
  if (parameters.sequence.size() > kProfileBytes) {
    box.bytes(std::span<const std::byte>(parameters.sequence).subspan(1, kProfileBytes));
  } else {
    box.zeros(kProfileBytes);
  }
  box.u8(kFourByteLengths);
  box.u8(kOneSequenceSet);
  box.u16(static_cast<std::uint32_t>(parameters.sequence.size()));
  box.bytes(parameters.sequence);
  box.u8(1);
  box.u16(static_cast<std::uint32_t>(parameters.picture.size()));
  box.bytes(parameters.picture);
  box.close(start);
}

void video_description(Boxes& box, const VideoTrack& track) {
  constexpr std::uint32_t kDotsPerInch72 = 0x00480000;
  constexpr std::uint32_t kColourDepth = 0x0018;
  constexpr std::uint32_t kNoColourTable = 0xFFFF;
  constexpr std::size_t kCompressorName = 32;
  const std::size_t entry = box.open("avc1");
  box.zeros(6);
  box.u16(1);  // uses the one data reference
  box.zeros(16);
  box.u16(track.width);
  box.u16(track.height);
  box.u32(kDotsPerInch72);
  box.u32(kDotsPerInch72);
  box.u32(0);
  box.u16(1);  // one frame per sample
  box.zeros(kCompressorName);
  box.u16(kColourDepth);
  box.u16(kNoColourTable);
  h264_configuration(box, track.parameters);
  box.close(entry);
}

// FLAC in MP4: a sound description of type "fLaC" carrying FLAC's own stream
// description in a "dfLa" box, as the format's mapping to MP4 defines it.
void audio_description(Boxes& box, const AudioTrack& track) {
  constexpr std::uint32_t kLastBlockStreamInfo = 0x80;  // "last metadata block" flag, block type 0
  constexpr std::uint32_t kLargestRateThatFits = 0xFFFF;
  const std::size_t entry = box.open("fLaC");
  box.zeros(6);
  box.u16(1);  // uses the one data reference
  box.zeros(8);
  box.u16(track.channels);
  box.u16(track.bits_per_sample);
  box.u32(0);
  // A 16.16 number, so rates above 65535 do not fit: then it is left 0 and the
  // stream description below is what counts.
  box.u32(track.sample_rate <= kLargestRateThatFits ? track.sample_rate << kWholePart : 0);
  const std::size_t specific = box.open("dfLa", 0, 0);
  box.u8(kLastBlockStreamInfo);
  box.u24(static_cast<std::uint32_t>(track.stream_info.size()));
  box.bytes(track.stream_info);
  box.close(specific);
  box.close(entry);
}

void empty_table(Boxes& box, std::string_view type) {
  const std::size_t start = box.open(type, 0, 0);
  box.u32(0);  // no entries
  box.close(start);
}

// The tables a complete file would keep its index in. In a fragmented one they are
// present and empty (the index is in the fragments); only the description is filled.
template <typename Describe>
void sample_tables(Boxes& box, Describe describe) {
  const std::size_t table = box.open("stbl");
  const std::size_t descriptions = box.open("stsd", 0, 0);
  box.u32(1);
  describe();
  box.close(descriptions);
  empty_table(box, "stts");  // durations
  empty_table(box, "stsc");  // grouping into chunks
  const std::size_t sizes = box.open("stsz", 0, 0);
  box.u32(0);  // no common size
  box.u32(0);  // no entries
  box.close(sizes);
  empty_table(box, "stco");  // chunk positions
  box.close(table);
}

struct TrackShape {
  std::uint32_t id = 0;
  std::uint32_t timescale = 0;
  std::uint32_t width = 0;   // 0 for sound
  std::uint32_t height = 0;  // 0 for sound
  bool sound = false;
};

// One track: its header, then what kind of media it is and how it is described.
template <typename Describe>
void track_box(Boxes& box, const TrackShape& shape, Describe describe) {
  constexpr std::uint32_t kEnabledInMovie = 0x3;
  constexpr std::uint32_t kUndeterminedLanguage = 0x55C4;
  const std::size_t trak = box.open("trak");

  const std::size_t header = box.open("tkhd", 0, kEnabledInMovie);
  box.u32(0);  // created
  box.u32(0);  // modified
  box.u32(shape.id);
  box.u32(0);
  box.u32(0);  // duration: unknown
  box.zeros(8);
  box.u16(0);                              // layer
  box.u16(shape.sound ? 1 : 0);            // alternate group
  box.u16(shape.sound ? kFullVolume : 0);  // volume
  box.u16(0);
  unity_matrix(box);
  box.u32(shape.width << kWholePart);
  box.u32(shape.height << kWholePart);
  box.close(header);

  const std::size_t media = box.open("mdia");
  const std::size_t media_header = box.open("mdhd", 0, 0);
  box.u32(0);  // created
  box.u32(0);  // modified
  box.u32(shape.timescale);
  box.u32(0);  // duration: unknown, the fragments carry it
  box.u16(kUndeterminedLanguage);
  box.u16(0);
  box.close(media_header);

  const std::size_t handler = box.open("hdlr", 0, 0);
  box.u32(0);
  box.text(shape.sound ? "soun" : "vide");
  box.zeros(kThreeWords);
  box.text(shape.sound ? "sound" : "video");
  box.u8(0);
  box.close(handler);

  const std::size_t information = box.open("minf");
  if (shape.sound) {
    const std::size_t sound_header = box.open("smhd", 0, 0);
    box.u32(0);  // balance, reserved
    box.close(sound_header);
  } else {
    const std::size_t video_header = box.open("vmhd", 0, 1);
    box.zeros(8);
    box.close(video_header);
  }
  const std::size_t data = box.open("dinf");
  const std::size_t references = box.open("dref", 0, 0);
  box.u32(1);
  box.close(box.open("url ", 0, 1));  // "the media is in this file"
  box.close(references);
  box.close(data);
  sample_tables(box, describe);
  box.close(information);
  box.close(media);

  box.close(trak);
}

// "This track has fragments": the defaults they may fall back on.
void fragment_defaults(Boxes& box, std::uint32_t track) {
  const std::size_t defaults = box.open("trex", 0, 0);
  box.u32(track);
  box.u32(1);  // the one sample description
  box.u32(0);
  box.u32(0);
  box.u32(0);
  box.close(defaults);
}

// Where the next start code (00 00 01) begins at or after `from`; the size if none.
std::size_t next_start_code(std::span<const std::byte> data, std::size_t from) noexcept {
  for (std::size_t index = from; index + 2 < data.size(); ++index) {
    if (data[index] == std::byte{0} && data[index + 1] == std::byte{0} && data[index + 2] == std::byte{1}) {
      return index;
    }
  }
  return data.size();
}

}  // namespace

std::size_t h264_frame_for_mp4(std::span<const std::byte> frame, std::vector<std::byte>& out,
                               H264Parameters* parameters) {
  constexpr std::size_t kStartCodeBytes = 3;
  constexpr std::uint8_t kTypeMask = 0x1F;
  constexpr std::uint8_t kSequenceSet = 7;
  constexpr std::uint8_t kPictureSet = 8;
  constexpr std::uint8_t kDelimiter = 9;
  const std::size_t before = out.size();
  Boxes writer(out);
  for (std::size_t start = next_start_code(frame, 0); start < frame.size();) {
    const std::size_t begin = start + kStartCodeBytes;
    std::size_t end = next_start_code(frame, begin);
    const std::size_t next = end;
    // A four-byte start code's leading zero belongs to it, not to this unit; so do
    // any other zeros before it.
    while (end > begin && frame[end - 1] == std::byte{0}) {
      --end;
    }
    if (begin < end) {
      const std::span<const std::byte> unit = frame.subspan(begin, end - begin);
      const std::uint8_t type = std::to_integer<std::uint8_t>(unit.front()) & kTypeMask;
      if (type == kSequenceSet || type == kPictureSet) {
        if (parameters != nullptr) {
          (type == kSequenceSet ? parameters->sequence : parameters->picture)
              .assign(unit.begin(), unit.end());
        }
      } else if (type != kDelimiter) {
        writer.u32(static_cast<std::uint32_t>(unit.size()));
        writer.bytes(unit);
      }
    }
    start = next;
  }
  return out.size() - before;
}

std::vector<std::byte> flac_stream_info(std::span<const std::byte> stream_header) {
  // "fLaC", one byte of flags and block type (0 = stream description), a 24-bit
  // length, then the description itself.
  constexpr std::size_t kMarkerBytes = 4;
  constexpr std::size_t kBlockHeaderBytes = 4;
  constexpr std::uint8_t kTypeMask = 0x7F;
  constexpr std::array<std::byte, kMarkerBytes> kMarker{std::byte{'f'}, std::byte{'L'}, std::byte{'a'},
                                                        std::byte{'C'}};
  if (stream_header.size() < kMarkerBytes + kBlockHeaderBytes + kStreamInfoBytes) {
    return {};
  }
  for (std::size_t index = 0; index < kMarkerBytes; ++index) {
    if (stream_header[index] != kMarker.at(index)) {
      return {};
    }
  }
  if ((std::to_integer<std::uint8_t>(stream_header[kMarkerBytes]) & kTypeMask) != 0) {
    return {};
  }
  const std::span<const std::byte> info =
      stream_header.subspan(kMarkerBytes + kBlockHeaderBytes, kStreamInfoBytes);
  return {info.begin(), info.end()};
}

std::vector<std::byte> fmp4_initialisation(const VideoTrack& video, const AudioTrack* audio) {
  std::vector<std::byte> out;
  Boxes box(out);

  const std::size_t type = box.open("ftyp");
  box.text("isom");
  box.u32(0);
  box.text("isomiso5avc1mp41");
  box.close(type);

  const std::size_t movie = box.open("moov");

  const std::size_t header = box.open("mvhd", 0, 0);
  box.u32(0);  // created
  box.u32(0);  // modified
  box.u32(video.timescale);
  box.u32(0);          // duration: unknown
  box.u32(kFixedOne);  // normal speed
  box.u16(kFullVolume);
  box.zeros(10);
  unity_matrix(box);
  box.zeros(24);
  box.u32((audio != nullptr ? kAudioTrackId : kVideoTrackId) + 1);  // the next unused track number
  box.close(header);

  track_box(box,
            TrackShape{.id = kVideoTrackId,
                       .timescale = video.timescale,
                       .width = video.width,
                       .height = video.height,
                       .sound = false},
            [&box, &video] { video_description(box, video); });
  if (audio != nullptr) {
    track_box(
        box,
        TrackShape{
            .id = kAudioTrackId, .timescale = audio->sample_rate, .width = 0, .height = 0, .sound = true},
        [&box, audio] { audio_description(box, *audio); });
  }

  const std::size_t extends = box.open("mvex");
  fragment_defaults(box, kVideoTrackId);
  if (audio != nullptr) {
    fragment_defaults(box, kAudioTrackId);
  }
  box.close(extends);

  box.close(movie);
  return out;
}

void fmp4_fragment(std::vector<std::byte>& out, std::uint32_t sequence, std::span<const TrackRun> runs) {
  constexpr std::uint32_t kOffsetsFromThisFragment = 0x020000;
  // Each sample states its duration, size and flags; the data offset is given.
  constexpr std::uint32_t kRunLayout = 0x000001U | 0x000100U | 0x000200U | 0x000400U;
  constexpr std::uint32_t kKeyFrame = 0x02000000;        // depends on no other frame
  constexpr std::uint32_t kDependentFrame = 0x01010000;  // depends on others; not a starting point
  constexpr std::size_t kBoxHeader = 8;
  Boxes box(out);
  const std::size_t fragment = box.open("moof");

  const std::size_t header = box.open("mfhd", 0, 0);
  box.u32(sequence);
  box.close(header);

  // Where each run's "data starts here" field is, to be filled in once the index's
  // size is known.
  std::vector<std::size_t> offset_fields;
  offset_fields.reserve(runs.size());
  for (const TrackRun& run : runs) {
    const std::size_t track = box.open("traf");
    const std::size_t track_header = box.open("tfhd", 0, kOffsetsFromThisFragment);
    box.u32(run.track);
    box.close(track_header);

    const std::size_t time = box.open("tfdt", 1, 0);
    box.u64(run.decode_time);
    box.close(time);

    const std::size_t samples = box.open("trun", 0, kRunLayout);
    box.u32(static_cast<std::uint32_t>(run.samples.size()));
    offset_fields.push_back(box.position());
    box.u32(0);
    for (const FragmentSample& sample : run.samples) {
      box.u32(sample.duration);
      box.u32(sample.bytes);
      box.u32(sample.key ? kKeyFrame : kDependentFrame);
    }
    box.close(samples);
    box.close(track);
  }
  box.close(fragment);

  // The data follows the index: each run's share starts where the one before ended,
  // counted from the fragment's first byte.
  std::size_t data_offset = (box.position() - fragment) + kBoxHeader;
  for (std::size_t index = 0; index < runs.size(); ++index) {
    box.put_u32(offset_fields.at(index), static_cast<std::uint32_t>(data_offset));
    data_offset += runs[index].data.size();
  }

  const std::size_t payload = box.open("mdat");
  for (const TrackRun& run : runs) {
    box.bytes(run.data);
  }
  box.close(payload);
}

void fmp4_fragment(std::vector<std::byte>& out, std::uint32_t sequence, std::uint64_t decode_time,
                   std::span<const FragmentSample> samples, std::span<const std::byte> data) {
  const std::array<TrackRun, 1> runs{
      TrackRun{.track = kVideoTrackId, .decode_time = decode_time, .samples = samples, .data = data}};
  fmp4_fragment(out, sequence, runs);
}

}  // namespace foc::video
