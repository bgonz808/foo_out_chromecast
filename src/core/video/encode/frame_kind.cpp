#include "frame_kind.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace foc::video {
namespace {

constexpr unsigned kBitsPerByte = 8;

// The first bytes of a unit's payload with the escape bytes taken out (inside a
// unit, 00 00 03 stands for 00 00), read bit by bit. A slice header's first fields
// fit in a handful of bytes, so only that many are kept.
class HeaderBits {
 public:
  explicit HeaderBits(std::span<const std::byte> payload) noexcept {
    unsigned zeros = 0;
    for (const std::byte raw : payload) {
      if (count_ == bytes_.size()) {
        break;
      }
      const auto value = std::to_integer<std::uint8_t>(raw);
      constexpr std::uint8_t kEscape = 3;
      if (zeros >= 2 && value == kEscape) {
        zeros = 0;
        continue;
      }
      zeros = value == 0 ? zeros + 1 : 0;
      bytes_.at(count_) = value;
      ++count_;
    }
  }

  // One bit; nothing once the kept bytes are used up.
  [[nodiscard]] std::optional<unsigned> bit() noexcept {
    if (position_ >= count_ * kBitsPerByte) {
      return std::nullopt;
    }
    const std::uint8_t byte = bytes_.at(position_ / kBitsPerByte);
    const unsigned shift = (kBitsPerByte - 1) - (position_ % kBitsPerByte);
    ++position_;
    return (static_cast<unsigned>(byte) >> shift) & 1U;
  }

  // An unsigned Exp-Golomb number: n zero bits, a one, then n more bits.
  [[nodiscard]] std::optional<unsigned> number() noexcept {
    constexpr unsigned kLongestPrefix = 16;
    unsigned zeros = 0;
    for (std::optional<unsigned> next = bit();; next = bit()) {
      if (!next) {
        return std::nullopt;
      }
      if (*next == 1) {
        break;
      }
      if (++zeros > kLongestPrefix) {
        return std::nullopt;
      }
    }
    unsigned value = 0;
    for (unsigned index = 0; index < zeros; ++index) {
      const std::optional<unsigned> next = bit();
      if (!next) {
        return std::nullopt;
      }
      value = (value << 1U) | *next;
    }
    return ((1U << zeros) - 1U) + value;
  }

 private:
  static constexpr std::size_t kKept = 16;
  std::array<std::uint8_t, kKept> bytes_{};
  std::size_t count_ = 0;
  std::size_t position_ = 0;
};

FrameKind h264_unit(std::span<const std::byte> unit) noexcept {
  constexpr std::uint8_t kTypeMask = 0x1F;
  constexpr std::uint8_t kSlice = 1;
  constexpr std::uint8_t kInstantRefresh = 5;
  const std::uint8_t type = std::to_integer<std::uint8_t>(unit.front()) & kTypeMask;
  if (type == kInstantRefresh) {
    return FrameKind::Key;
  }
  if (type != kSlice) {
    return FrameKind::Unknown;  // a parameter set, a message, a delimiter
  }
  HeaderBits bits(unit.subspan(1));
  if (!bits.number()) {  // first_mb_in_slice
    return FrameKind::Unknown;
  }
  const std::optional<unsigned> slice_type = bits.number();
  if (!slice_type) {
    return FrameKind::Unknown;
  }
  // 0..4 and 5..9 mean the same five types.
  constexpr unsigned kTypes = 5;
  switch (*slice_type % kTypes) {
    case 0:
    case 3:  // "switching P": still predicted
      return FrameKind::Predicted;
    case 1:
      return FrameKind::Bidirectional;
    default:
      return FrameKind::Intra;
  }
}

FrameKind hevc_unit(std::span<const std::byte> unit) noexcept {
  constexpr unsigned kTypeMask = 0x3F;
  constexpr unsigned kLastOrdinaryPicture = 9;
  constexpr unsigned kFirstRandomAccess = 16;
  constexpr unsigned kLastRandomAccess = 21;
  constexpr std::size_t kHeaderBytes = 2;
  if (unit.size() <= kHeaderBytes) {
    return FrameKind::Unknown;
  }
  const unsigned type = (std::to_integer<unsigned>(unit.front()) >> 1U) & kTypeMask;
  if (type >= kFirstRandomAccess && type <= kLastRandomAccess) {
    return FrameKind::Key;
  }
  if (type > kLastOrdinaryPicture) {
    return FrameKind::Unknown;  // parameter sets, messages, delimiters, reserved
  }
  HeaderBits bits(unit.subspan(kHeaderBytes));
  const std::optional<unsigned> first_in_picture = bits.bit();
  if (!first_in_picture || *first_in_picture == 0) {
    return FrameKind::Unknown;  // a later slice of the picture: the first one decides
  }
  if (!bits.number()) {  // slice_pic_parameter_set_id
    return FrameKind::Unknown;
  }
  const std::optional<unsigned> slice_type = bits.number();
  if (!slice_type) {
    return FrameKind::Unknown;
  }
  switch (*slice_type) {
    case 0:
      return FrameKind::Bidirectional;
    case 1:
      return FrameKind::Predicted;
    case 2:
      return FrameKind::Intra;
    default:
      return FrameKind::Unknown;
  }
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

std::string_view frame_kind_name(FrameKind kind) noexcept {
  switch (kind) {
    case FrameKind::Key:
      return "key";
    case FrameKind::Intra:
      return "I";
    case FrameKind::Predicted:
      return "P";
    case FrameKind::Bidirectional:
      return "B";
    case FrameKind::Unknown:
      break;
  }
  return "unknown";
}

FrameKind classify_frame(Codec codec, std::span<const std::byte> frame) noexcept {
  constexpr std::size_t kStartCodeBytes = 3;
  for (std::size_t start = next_start_code(frame, 0); start < frame.size();) {
    const std::size_t begin = start + kStartCodeBytes;
    const std::size_t end = next_start_code(frame, begin);
    if (begin < end) {
      const std::span<const std::byte> unit = frame.subspan(begin, end - begin);
      const FrameKind kind = codec == Codec::Hevc ? hevc_unit(unit) : h264_unit(unit);
      if (kind != FrameKind::Unknown) {
        return kind;  // the first picture unit decides
      }
    }
    start = end;
  }
  return FrameKind::Unknown;
}

}  // namespace foc::video
