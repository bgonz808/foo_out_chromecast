// foc_zip - writes a byte-for-byte reproducible zip archive.
//
//   foc_zip <output.zip> <base-directory> <member>...
//
// General-purpose archivers record file-system timestamps (modification, access and
// creation time) and whatever order the directory happened to list, so two builds
// of identical content yield different archives. This writer records nothing but
// the members' names and bytes:
//
//   * members appear in exactly the order given on the command line;
//   * every timestamp is the fixed zip epoch (1980-01-01 00:00:00);
//   * no extra fields, no comments, no host attributes;
//   * data is compressed by the deflate implementation in this file, not by a
//     library, so no compressor version can affect the output.
//
// The result is a plain zip that any extractor (including foobar2000's component
// installer) reads.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr std::uint32_t kLocalHeaderSignature = 0x04034B50;
constexpr std::uint32_t kCentralHeaderSignature = 0x02014B50;
constexpr std::uint32_t kEndOfCentralDirectorySignature = 0x06054B50;
constexpr std::uint16_t kVersion = 20;            // zip 2.0: the baseline every reader supports
constexpr std::uint16_t kFlagUtf8Names = 0x0800;  // member names are UTF-8
constexpr std::uint16_t kMethodStored = 0;
constexpr std::uint16_t kMethodDeflated = 8;
constexpr std::uint16_t kDosTime = 0;       // 00:00:00
constexpr std::uint16_t kDosDate = 0x0021;  // 1980-01-01
constexpr unsigned kBitsPerByte = 8;
constexpr std::uint32_t kByteMask = 0xFF;

// CRC-32 (IEEE 802.3), as the zip format requires.
constexpr std::array<std::uint32_t, 256> make_crc_table() {
  constexpr std::uint32_t kPolynomial = 0xEDB88320;
  std::array<std::uint32_t, 256> table{};
  for (std::uint32_t index = 0; index < table.size(); ++index) {
    std::uint32_t value = index;
    for (unsigned bit = 0; bit < kBitsPerByte; ++bit) {
      value = (value & 1U) != 0 ? (value >> 1U) ^ kPolynomial : value >> 1U;
    }
    table.at(index) = value;
  }
  return table;
}

std::uint32_t crc32(std::span<const char> data) {
  static constexpr std::array<std::uint32_t, 256> kTable = make_crc_table();
  std::uint32_t crc = std::numeric_limits<std::uint32_t>::max();
  for (const char ch : data) {
    crc = kTable.at((crc ^ static_cast<unsigned char>(ch)) & kByteMask) ^ (crc >> kBitsPerByte);
  }
  return ~crc;
}

// Appends `value` as `byte_count` little-endian bytes.
void put(std::string& out, std::uint32_t value, unsigned byte_count) {
  for (unsigned index = 0; index < byte_count; ++index) {
    out.push_back(static_cast<char>((value >> (index * kBitsPerByte)) & kByteMask));
  }
}

// ---------------------------------------------------------------- deflate (RFC 1951)
//
// One block with the format's fixed Huffman codes, matches found with hash chains
// and one step of lazy evaluation. Simpler than a library's and a few points behind
// its best, which is a fair price for output that depends on nothing but this file.

constexpr std::size_t kWindow = 32768;
constexpr std::size_t kMinMatch = 3;
constexpr std::size_t kMaxMatch = 258;
constexpr std::size_t kHashSize = std::size_t{1} << 15U;
constexpr std::size_t kNoPosition = std::numeric_limits<std::size_t>::max();

// Writes bits least significant first, as deflate packs them.
class BitSink {
 public:
  void bits(std::uint32_t value, unsigned count) {
    accumulator_ |= std::uint64_t{value} << held_;
    held_ += count;
    while (held_ >= kBitsPerByte) {
      out_.push_back(static_cast<char>(accumulator_ & kByteMask));
      accumulator_ >>= kBitsPerByte;
      held_ -= kBitsPerByte;
    }
  }

  // A Huffman code: unlike everything else, most significant bit first.
  void code(std::uint32_t value, unsigned length) {
    std::uint32_t reversed = 0;
    for (unsigned bit = 0; bit < length; ++bit) {
      reversed = (reversed << 1U) | ((value >> bit) & 1U);
    }
    bits(reversed, length);
  }

  [[nodiscard]] std::string finish() {
    if (held_ != 0) {
      out_.push_back(static_cast<char>(accumulator_ & kByteMask));
    }
    return std::move(out_);
  }

 private:
  std::string out_;
  std::uint64_t accumulator_ = 0;
  unsigned held_ = 0;
};

void put_literal(BitSink& sink, unsigned char byte) {
  constexpr unsigned kShortLimit = 144;
  constexpr unsigned kShortBase = 0x30;
  constexpr unsigned kLongBase = 0x190;
  constexpr unsigned kShortBits = 8;
  constexpr unsigned kLongBits = 9;
  if (byte < kShortLimit) {
    sink.code(kShortBase + byte, kShortBits);
  } else {
    sink.code(kLongBase + (byte - kShortLimit), kLongBits);
  }
}

// Lengths and distances are coded as one of a table's ranges: the range's symbol,
// then how far into the range the value lies, in that range's extra bits.
template <std::size_t Count>
std::size_t range_of(const std::array<std::uint16_t, Count>& bases, std::size_t value) {
  std::size_t index = Count - 1;
  while (bases.at(index) > value) {
    --index;
  }
  return index;
}

void put_match(BitSink& sink, std::size_t length, std::size_t distance) {
  constexpr std::array<std::uint16_t, 29> kLengthBases{3,  4,  5,  6,   7,   8,   9,   10,  11, 13,
                                                       15, 17, 19, 23,  27,  31,  35,  43,  51, 59,
                                                       67, 83, 99, 115, 131, 163, 195, 227, 258};
  constexpr std::array<std::uint8_t, 29> kLengthExtraBits{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                                          2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
  constexpr std::array<std::uint16_t, 30> kDistanceBases{
      1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
      193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
  constexpr std::array<std::uint8_t, 30> kDistanceExtraBits{
      0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
  constexpr std::size_t kSevenBitSymbols = 23;  // length symbols 257..279 have 7-bit codes
  constexpr unsigned kSevenBits = 7;
  constexpr unsigned kEightBits = 8;
  constexpr unsigned kEightBitBase = 0xC0;
  constexpr unsigned kDistanceBits = 5;
  const std::size_t length_index = range_of(kLengthBases, length);
  if (length_index < kSevenBitSymbols) {
    sink.code(static_cast<std::uint32_t>(length_index + 1), kSevenBits);
  } else {
    sink.code(static_cast<std::uint32_t>(kEightBitBase + (length_index - kSevenBitSymbols)), kEightBits);
  }
  sink.bits(static_cast<std::uint32_t>(length - kLengthBases.at(length_index)),
            kLengthExtraBits.at(length_index));
  const std::size_t distance_index = range_of(kDistanceBases, distance);
  sink.code(static_cast<std::uint32_t>(distance_index), kDistanceBits);
  sink.bits(static_cast<std::uint32_t>(distance - kDistanceBases.at(distance_index)),
            kDistanceExtraBits.at(distance_index));
}

// Finds earlier occurrences of the bytes at a position through chains of positions
// that share a hash of their first three bytes.
class Matcher {
 public:
  Matcher() : head_(kHashSize, kNoPosition), previous_(kWindow, kNoPosition) {}

  struct Match {
    std::size_t length = 0;
    std::size_t distance = 0;
  };

  // The longest match for the bytes at `position`, among recent positions.
  [[nodiscard]] Match longest(std::span<const char> bytes, std::size_t position) const {
    constexpr int kChainLimit = 512;
    Match best;
    if (position + kMinMatch > bytes.size()) {
      return best;
    }
    const std::size_t limit = std::min(kMaxMatch, bytes.size() - position);
    std::size_t candidate = head_.at(hash(bytes, position));
    for (int steps = 0; steps < kChainLimit && candidate != kNoPosition && position - candidate <= kWindow;
         ++steps) {
      std::size_t length = 0;
      while (length < limit && bytes[candidate + length] == bytes[position + length]) {
        ++length;
      }
      if (length > best.length) {
        best = {.length = length, .distance = position - candidate};
        if (length == limit) {
          break;
        }
      }
      candidate = previous_.at(candidate % kWindow);
    }
    return best.length >= kMinMatch ? best : Match{};
  }

  // Makes `position` findable by later ones.
  void insert(std::span<const char> bytes, std::size_t position) {
    if (position + kMinMatch > bytes.size()) {
      return;
    }
    const std::size_t slot = hash(bytes, position);
    previous_.at(position % kWindow) = head_.at(slot);
    head_.at(slot) = position;
  }

 private:
  [[nodiscard]] static std::size_t hash(std::span<const char> bytes, std::size_t position) {
    constexpr std::uint32_t kMultiplier = 2654435761U;
    constexpr unsigned kShift = 17;  // keeps 15 bits
    const std::uint32_t three =
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[position])) << 16U) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[position + 1])) << kBitsPerByte) |
        static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[position + 2]));
    return (three * kMultiplier) >> kShift;
  }

  std::vector<std::size_t> head_;
  std::vector<std::size_t> previous_;
};

std::string deflate(std::span<const char> data) {
  constexpr unsigned kEndOfBlockBits = 7;
  BitSink sink;
  sink.bits(1, 1);  // last block
  sink.bits(1, 2);  // fixed Huffman codes
  Matcher matcher;
  std::size_t position = 0;
  while (position < data.size()) {
    Matcher::Match match = matcher.longest(data, position);
    matcher.insert(data, position);
    if (match.length == 0) {
      put_literal(sink, static_cast<unsigned char>(data[position]));
      ++position;
      continue;
    }
    // Lazy evaluation: if starting one byte later gives a longer match, this byte
    // goes out as a literal and the longer match is taken instead.
    if (match.length < kMaxMatch) {
      const Matcher::Match next = matcher.longest(data, position + 1);
      if (next.length > match.length) {
        put_literal(sink, static_cast<unsigned char>(data[position]));
        ++position;
        matcher.insert(data, position);
        match = next;
      }
    }
    put_match(sink, match.length, match.distance);
    for (std::size_t covered = 1; covered < match.length; ++covered) {
      matcher.insert(data, position + covered);
    }
    position += match.length;
  }
  sink.code(0, kEndOfBlockBits);  // end of block
  return sink.finish();
}

// ---------------------------------------------------------------- zip

struct Member {
  std::string name;  // forward slashes, relative
  std::uint16_t method = kMethodStored;
  std::uint32_t crc = 0;
  std::uint32_t stored_size = 0;  // as it lies in the archive
  std::uint32_t size = 0;
  std::uint32_t offset = 0;  // of its local header
};

// The fields shared by a local header and a central-directory entry.
void put_common(std::string& out, const Member& member) {
  put(out, kVersion, 2);
  put(out, kFlagUtf8Names, 2);
  put(out, member.method, 2);
  put(out, kDosTime, 2);
  put(out, kDosDate, 2);
  put(out, member.crc, 4);
  put(out, member.stored_size, 4);
  put(out, member.size, 4);
  put(out, static_cast<std::uint32_t>(member.name.size()), 2);
  put(out, 0, 2);  // extra field length
}

std::vector<char> read_file(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    throw std::runtime_error("cannot open " + path.string());
  }
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

// Without the zip64 extension every size and offset must fit in 32 bits. Takes
// 64-bit operands so the test is meaningful where size_t itself is 32 bits wide.
bool fits_in_zip32(std::uint64_t first, std::uint64_t second = 0) noexcept {
  return first + second <= std::numeric_limits<std::uint32_t>::max();
}

void write_archive(const std::filesystem::path& output, const std::filesystem::path& base,
                   std::span<const std::string_view> names) {
  constexpr std::size_t kMaxMembers = std::numeric_limits<std::uint16_t>::max();
  if (names.size() > kMaxMembers) {
    throw std::runtime_error("too many members");
  }

  std::string archive;
  std::vector<Member> members;
  for (const std::string_view name : names) {
    const std::vector<char> data = read_file(base / std::filesystem::path(name));
    if (!fits_in_zip32(archive.size(), data.size())) {
      throw std::runtime_error("archive would exceed 4 GiB");
    }
    // Compressed, unless that would not make it smaller.
    const std::string compressed = deflate(data);
    const bool smaller = compressed.size() < data.size();
    Member member{.name = std::string(name),
                  .method = smaller ? kMethodDeflated : kMethodStored,
                  .crc = crc32(data),
                  .stored_size = static_cast<std::uint32_t>(smaller ? compressed.size() : data.size()),
                  .size = static_cast<std::uint32_t>(data.size()),
                  .offset = static_cast<std::uint32_t>(archive.size())};
    put(archive, kLocalHeaderSignature, 4);
    put_common(archive, member);
    archive += member.name;
    if (smaller) {
      archive += compressed;
    } else {
      archive.append(data.begin(), data.end());
    }
    members.push_back(std::move(member));
  }

  const std::size_t directory_offset = archive.size();
  for (const Member& member : members) {
    put(archive, kCentralHeaderSignature, 4);
    put(archive, kVersion, 2);  // version made by: host 0 (FAT), i.e. no host attributes
    put_common(archive, member);
    put(archive, 0, 2);  // comment length
    put(archive, 0, 2);  // disk number
    put(archive, 0, 2);  // internal attributes
    put(archive, 0, 4);  // external attributes
    put(archive, member.offset, 4);
    archive += member.name;
  }
  const std::size_t directory_size = archive.size() - directory_offset;
  if (!fits_in_zip32(archive.size())) {
    throw std::runtime_error("archive would exceed 4 GiB");
  }

  const auto count = static_cast<std::uint32_t>(members.size());
  put(archive, kEndOfCentralDirectorySignature, 4);
  put(archive, 0, 2);  // this disk
  put(archive, 0, 2);  // disk with the central directory
  put(archive, count, 2);
  put(archive, count, 2);
  put(archive, static_cast<std::uint32_t>(directory_size), 4);
  put(archive, static_cast<std::uint32_t>(directory_offset), 4);
  put(archive, 0, 2);  // comment length

  std::ofstream out(output, std::ios::binary);  // an output stream truncates by default
  out.write(archive.data(), static_cast<std::streamsize>(archive.size()));
  if (!out) {
    throw std::runtime_error("cannot write " + output.string());
  }
}

int run(std::span<const std::string_view> arguments) {
  if (arguments.size() < 3) {
    (void)std::fputs("usage: foc_zip <output.zip> <base-directory> <member>...\n", stderr);
    return 2;
  }
  write_archive(std::filesystem::path(arguments[0]), std::filesystem::path(arguments[1]),
                arguments.subspan(2));
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const std::span<char*> raw(argv, static_cast<std::size_t>(argc));
    std::vector<std::string_view> arguments;
    for (const char* argument : raw.subspan(raw.empty() ? 0 : 1)) {
      arguments.emplace_back(argument);
    }
    return run(arguments);
  } catch (const std::exception& error) {
    // C stdio here: iostream output can itself throw, and nothing may escape main().
    (void)std::fputs("foc_zip: ", stderr);
    (void)std::fputs(error.what(), stderr);
    (void)std::fputs("\n", stderr);
  } catch (...) {
    (void)std::fputs("foc_zip: unknown error\n", stderr);
  }
  return 1;
}
