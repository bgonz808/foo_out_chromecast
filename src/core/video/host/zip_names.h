// The names of the entries a reader of a zip archive comes to, from the bytes of its
// reads in turn: each entry's data follows a local header ("PK" 3 4, 30 bytes) and the
// entry's name. A test aid (copy_reads.cpp) feeds it a visualizer copy's reads, and so
// tells which preset projectM read from its data.zip when - which one drew slowly.
//
// A header read alone (30 bytes, as minizip does) has its name in the read after it; a
// name cut off by the end of a read is left out (a reader that reads big blocks reads
// the data after the name as well, in the same read).
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace foc::video {

class ZipNames {
 public:
  // Calls told(std::string_view name) for each entry name in `bytes`.
  template <class Told>
  void read(std::span<const std::byte> bytes, const Told& told) {
    if (name_due_ != 0) {
      const std::size_t length = name_due_;
      name_due_ = 0;
      if (bytes.size() >= length) {
        told(text(bytes.first(length)));
      }
      return;
    }
    for (std::size_t at = 0; at + kHeader <= bytes.size(); ++at) {
      if (!header_at(bytes, at)) {
        continue;
      }
      const std::size_t length = std::to_integer<std::size_t>(bytes[at + kNameLength]) |
                                 (std::to_integer<std::size_t>(bytes[at + kNameLength + 1]) << kByteBits);
      const std::size_t name_at = at + kHeader;
      if (name_at == bytes.size()) {
        name_due_ = static_cast<std::uint16_t>(length);
      } else if (name_at + length <= bytes.size()) {
        told(text(bytes.subspan(name_at, length)));
      }
      at = name_at - 1;
    }
  }

 private:
  static constexpr std::size_t kHeader = 30;      // a local header's fixed part
  static constexpr std::size_t kNameLength = 26;  // its name's length (two bytes, low first)
  static constexpr std::size_t kByteBits = 8;

  [[nodiscard]] static bool header_at(std::span<const std::byte> bytes, std::size_t at) noexcept {
    constexpr std::byte kP{'P'};
    constexpr std::byte kK{'K'};
    constexpr std::byte kThree{3};
    constexpr std::byte kFour{4};
    return bytes[at] == kP && bytes[at + 1] == kK && bytes[at + 2] == kThree && bytes[at + 3] == kFour;
  }

  [[nodiscard]] static std::string_view text(std::span<const std::byte> bytes) noexcept {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast) - bytes read as text
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
  }

  std::uint16_t name_due_ = 0;  // a header read alone: its name's length, in the next read
};

}  // namespace foc::video
