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

constexpr std::uint32_t kTrackId = 1;
constexpr std::uint32_t kFixedOne = 0x00010000;  // 1.0 in 16.16 fixed point
constexpr std::size_t kThreeWords = 12;          // three unused 32-bit fields

// The identity transformation every header carries.
void unity_matrix(Boxes& box) {
  constexpr std::uint32_t kLastOne = 0x40000000;  // 1.0 in 2.30 fixed point
  box.u32(kFixedOne);
  box.zeros(kThreeWords);
  box.u32(kFixedOne);
  box.zeros(kThreeWords);
  box.u32(kLastOne);
}

// What the decoder needs before the first frame: profile, level, parameter sets.
void decoder_configuration(Boxes& box, const H264Parameters& parameters) {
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

void sample_description(Boxes& box, const VideoTrack& track) {
  constexpr std::uint32_t kDotsPerInch72 = 0x00480000;
  constexpr std::uint32_t kColourDepth = 0x0018;
  constexpr std::uint32_t kNoColourTable = 0xFFFF;
  constexpr std::size_t kCompressorName = 32;
  const std::size_t descriptions = box.open("stsd", 0, 0);
  box.u32(1);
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
  decoder_configuration(box, track.parameters);
  box.close(entry);
  box.close(descriptions);
}

// The tables a complete file would keep its index in. In a fragmented one they are
// present and empty: the index is in the fragments.
void empty_table(Boxes& box, std::string_view type) {
  const std::size_t start = box.open(type, 0, 0);
  box.u32(0);  // no entries
  box.close(start);
}

void empty_tables(Boxes& box, const VideoTrack& track) {
  const std::size_t table = box.open("stbl");
  sample_description(box, track);
  empty_table(box, "stts");  // durations
  empty_table(box, "stsc");  // grouping into chunks
  const std::size_t sizes = box.open("stsz", 0, 0);
  box.u32(0);  // no common size
  box.u32(0);  // no entries
  box.close(sizes);
  empty_table(box, "stco");  // chunk positions
  box.close(table);
}

void media(Boxes& box, const VideoTrack& track) {
  constexpr std::uint32_t kUndeterminedLanguage = 0x55C4;
  const std::size_t start = box.open("mdia");

  const std::size_t header = box.open("mdhd", 0, 0);
  box.u32(0);  // created
  box.u32(0);  // modified
  box.u32(track.timescale);
  box.u32(0);  // duration: unknown, the fragments carry it
  box.u16(kUndeterminedLanguage);
  box.u16(0);
  box.close(header);

  const std::size_t handler = box.open("hdlr", 0, 0);
  box.u32(0);
  box.text("vide");
  box.zeros(kThreeWords);
  box.text("video");
  box.u8(0);
  box.close(handler);

  const std::size_t information = box.open("minf");
  const std::size_t video_header = box.open("vmhd", 0, 1);
  box.zeros(8);
  box.close(video_header);
  const std::size_t data = box.open("dinf");
  const std::size_t references = box.open("dref", 0, 0);
  box.u32(1);
  box.close(box.open("url ", 0, 1));  // "the media is in this file"
  box.close(references);
  box.close(data);
  empty_tables(box, track);
  box.close(information);

  box.close(start);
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

std::vector<std::byte> fmp4_initialisation(const VideoTrack& track) {
  std::vector<std::byte> out;
  Boxes box(out);

  const std::size_t type = box.open("ftyp");
  box.text("isom");
  box.u32(0);
  box.text("isomiso5avc1mp41");
  box.close(type);

  const std::size_t movie = box.open("moov");

  const std::size_t header = box.open("mvhd", 0, 0);
  constexpr std::uint32_t kFullVolume = 0x0100;
  box.u32(0);  // created
  box.u32(0);  // modified
  box.u32(track.timescale);
  box.u32(0);          // duration: unknown
  box.u32(kFixedOne);  // normal speed
  box.u16(kFullVolume);
  box.zeros(10);
  unity_matrix(box);
  box.zeros(24);
  box.u32(kTrackId + 1);  // the next unused track number
  box.close(header);

  const std::size_t trak = box.open("trak");
  constexpr std::uint32_t kEnabledInMovie = 0x3;
  constexpr unsigned kWholePixels = 16;
  const std::size_t track_header = box.open("tkhd", 0, kEnabledInMovie);
  box.u32(0);
  box.u32(0);
  box.u32(kTrackId);
  box.u32(0);
  box.u32(0);  // duration: unknown
  box.zeros(8);
  box.u16(0);  // layer
  box.u16(0);  // alternate group
  box.u16(0);  // volume: none, it is video
  box.u16(0);
  unity_matrix(box);
  box.u32(track.width << kWholePixels);
  box.u32(track.height << kWholePixels);
  box.close(track_header);
  media(box, track);
  box.close(trak);

  // "There are fragments": the defaults they may fall back on.
  const std::size_t extends = box.open("mvex");
  const std::size_t defaults = box.open("trex", 0, 0);
  box.u32(kTrackId);
  box.u32(1);  // the one sample description
  box.u32(0);
  box.u32(0);
  box.u32(0);
  box.close(defaults);
  box.close(extends);

  box.close(movie);
  return out;
}

void fmp4_fragment(std::vector<std::byte>& out, std::uint32_t sequence, std::uint64_t decode_time,
                   std::span<const FragmentSample> samples, std::span<const std::byte> data) {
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

  const std::size_t track = box.open("traf");
  const std::size_t track_header = box.open("tfhd", 0, kOffsetsFromThisFragment);
  box.u32(kTrackId);
  box.close(track_header);

  const std::size_t time = box.open("tfdt", 1, 0);
  box.u64(decode_time);
  box.close(time);

  const std::size_t run = box.open("trun", 0, kRunLayout);
  box.u32(static_cast<std::uint32_t>(samples.size()));
  const std::size_t offset_at = box.position();
  box.u32(0);  // where the frames start, counted from this fragment's first byte
  for (const FragmentSample& sample : samples) {
    box.u32(sample.duration);
    box.u32(sample.bytes);
    box.u32(sample.key ? kKeyFrame : kDependentFrame);
  }
  box.close(run);
  box.close(track);
  box.close(fragment);
  box.put_u32(offset_at, static_cast<std::uint32_t>((box.position() - fragment) + kBoxHeader));

  const std::size_t payload = box.open("mdat");
  box.bytes(data);
  box.close(payload);
}

}  // namespace foc::video
