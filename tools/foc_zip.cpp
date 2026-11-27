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
//   * data is stored uncompressed, so no compressor version can affect the output.
//
// The result is a plain zip that any extractor (including foobar2000's component
// installer) reads.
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
#include <vector>

namespace {

constexpr std::uint32_t kLocalHeaderSignature = 0x04034B50;
constexpr std::uint32_t kCentralHeaderSignature = 0x02014B50;
constexpr std::uint32_t kEndOfCentralDirectorySignature = 0x06054B50;
constexpr std::uint16_t kVersion = 20;            // zip 2.0: the baseline every reader supports
constexpr std::uint16_t kFlagUtf8Names = 0x0800;  // member names are UTF-8
constexpr std::uint16_t kMethodStored = 0;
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

struct Member {
  std::string name;  // forward slashes, relative
  std::uint32_t crc = 0;
  std::uint32_t size = 0;
  std::uint32_t offset = 0;  // of its local header
};

// The fields shared by a local header and a central-directory entry.
void put_common(std::string& out, const Member& member) {
  put(out, kVersion, 2);
  put(out, kFlagUtf8Names, 2);
  put(out, kMethodStored, 2);
  put(out, kDosTime, 2);
  put(out, kDosDate, 2);
  put(out, member.crc, 4);
  put(out, member.size, 4);  // compressed size: identical, data is stored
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
    Member member{.name = std::string(name),
                  .crc = crc32(data),
                  .size = static_cast<std::uint32_t>(data.size()),
                  .offset = static_cast<std::uint32_t>(archive.size())};
    put(archive, kLocalHeaderSignature, 4);
    put_common(archive, member);
    archive += member.name;
    archive.append(data.begin(), data.end());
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
