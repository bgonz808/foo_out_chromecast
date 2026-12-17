#include "cast_message.h"

#include <algorithm>
#include <bit>
#include <iterator>
#include <string_view>

#include "attributes.h"

namespace foc {
namespace {

// Protobuf wire types.
enum class WireType : std::uint8_t { Varint = 0, Fixed64 = 1, LengthDelimited = 2, Fixed32 = 5 };

// CastMessage field numbers.
enum class Field : std::uint8_t {
  Unknown = 0,  // any field number this code does not know
  ProtocolVersion = 1,
  SourceId = 2,
  DestinationId = 3,
  Namespace = 4,
  PayloadType = 5,
  PayloadUtf8 = 6,
  PayloadBinary = 7
};

constexpr std::uint64_t kProtocolVersionCastV2 = 0;
constexpr std::uint64_t kPayloadTypeString = 0;
constexpr std::uint64_t kPayloadTypeBinary = 1;

constexpr std::uint64_t kHighestKnownField = 7;
constexpr unsigned kWireTypeBits = 3;
constexpr std::uint64_t kWireTypeMask = 0x7;
constexpr std::uint64_t kVarintPayloadMask = 0x7F;
constexpr std::uint64_t kVarintContinuation = 0x80;
constexpr unsigned kVarintPayloadBits = 7;
constexpr unsigned kVarintMaxBytes = 10;
constexpr std::size_t kFixed64Size = 8;
constexpr std::size_t kFixed32Size = 4;

void put_varint(ByteBuffer& out, std::uint64_t value) {
  while (value > kVarintPayloadMask) {
    out.push_back(static_cast<std::byte>((value & kVarintPayloadMask) | kVarintContinuation));
    value >>= kVarintPayloadBits;
  }
  out.push_back(static_cast<std::byte>(value));
}

void put_tag(ByteBuffer& out, Field field, WireType type) {
  put_varint(out, (static_cast<std::uint64_t>(field) << kWireTypeBits) | static_cast<std::uint64_t>(type));
}

void put_varint_field(ByteBuffer& out, Field field, std::uint64_t value) {
  put_tag(out, field, WireType::Varint);
  put_varint(out, value);
}

void put_bytes_field(ByteBuffer& out, Field field, std::span<const std::byte> bytes) {
  put_tag(out, field, WireType::LengthDelimited);
  put_varint(out, bytes.size());
  out.insert(out.end(), bytes.begin(), bytes.end());
}

void put_string_field(ByteBuffer& out, Field field, std::string_view text) {
  put_bytes_field(out, field, std::as_bytes(std::span(text)));
}

// Forward-only cursor over a message body. Every read is bounds-checked and reports
// failure instead of running past the end.
class Reader {
 public:
  explicit Reader(std::span<const std::byte> data FOC_LIFETIMEBOUND) noexcept : data_(data) {}

  [[nodiscard]] bool at_end() const noexcept { return data_.empty(); }

  [[nodiscard]] std::optional<std::uint64_t> varint() noexcept {
    std::uint64_t value = 0;
    for (unsigned index = 0; index < kVarintMaxBytes; ++index) {
      if (data_.empty()) {
        return std::nullopt;
      }
      const auto byte = std::to_integer<std::uint64_t>(data_.front());
      data_ = data_.subspan(1);
      value |= (byte & kVarintPayloadMask) << (index * kVarintPayloadBits);
      if ((byte & kVarintContinuation) == 0) {
        return value;
      }
    }
    return std::nullopt;  // longer than any 64-bit varint
  }

  [[nodiscard]] std::optional<std::span<const std::byte>> bytes(std::uint64_t length) noexcept {
    if (length > data_.size()) {
      return std::nullopt;
    }
    const auto count = static_cast<std::size_t>(length);
    const std::span<const std::byte> result = data_.first(count);
    data_ = data_.subspan(count);
    return result;
  }

  [[nodiscard]] std::optional<std::span<const std::byte>> length_delimited() noexcept {
    const std::optional<std::uint64_t> length = varint();
    return length ? bytes(*length) : std::nullopt;
  }

 private:
  std::span<const std::byte> data_;
};

// Bytes as text, into `text` (its room reused).
void assign_text(std::string& text, std::span<const std::byte> bytes) {
  text.resize(bytes.size());
  std::ranges::transform(bytes, text.begin(), [](std::byte value) { return std::to_integer<char>(value); });
}

// What the decoder has seen so far; all four are `required` in the schema.
struct Seen {
  bool source = false;
  bool destination = false;
  bool name_space = false;
  bool payload_type = false;

  [[nodiscard]] bool complete() const noexcept { return source && destination && name_space && payload_type; }
};

bool decode_varint_field(Field field, std::uint64_t value, CastMessage& message, Seen& seen) noexcept {
  if (field == Field::PayloadType) {
    if (value != kPayloadTypeString && value != kPayloadTypeBinary) {
      return false;
    }
    message.binary = value == kPayloadTypeBinary;
    seen.payload_type = true;
  }
  // protocol_version and unknown varint fields carry nothing we act on.
  return true;
}

void decode_bytes_field(Field field, std::span<const std::byte> bytes, CastMessage& message, Seen& seen) {
  switch (field) {
    case Field::SourceId:
      assign_text(message.source_id, bytes);
      seen.source = true;
      break;
    case Field::DestinationId:
      assign_text(message.destination_id, bytes);
      seen.destination = true;
      break;
    case Field::Namespace:
      assign_text(message.name_space, bytes);
      seen.name_space = true;
      break;
    case Field::PayloadUtf8:
      assign_text(message.payload_utf8, bytes);
      break;
    case Field::PayloadBinary:
      message.payload_binary.assign(bytes.begin(), bytes.end());
      break;
    case Field::Unknown:
    case Field::ProtocolVersion:
    case Field::PayloadType:
      break;  // unknown, or the wrong wire type for a known field: ignore
  }
}

// Decodes one field. Returns false on malformed input.
bool decode_field(Reader& reader, CastMessage& message, Seen& seen) {
  const std::optional<std::uint64_t> tag = reader.varint();
  if (!tag) {
    return false;
  }
  // Field numbers are unbounded on the wire; fold everything unknown into one value
  // before narrowing, so a large number can never alias a known field.
  const std::uint64_t number = *tag >> kWireTypeBits;
  const Field field = number <= kHighestKnownField ? static_cast<Field>(number) : Field::Unknown;
  switch (static_cast<WireType>(*tag & kWireTypeMask)) {
    case WireType::Varint: {
      const std::optional<std::uint64_t> value = reader.varint();
      return value && decode_varint_field(field, *value, message, seen);
    }
    case WireType::LengthDelimited: {
      const std::optional<std::span<const std::byte>> bytes = reader.length_delimited();
      if (!bytes) {
        return false;
      }
      decode_bytes_field(field, *bytes, message, seen);
      return true;
    }
    case WireType::Fixed64:
      return reader.bytes(kFixed64Size).has_value();
    case WireType::Fixed32:
      return reader.bytes(kFixed32Size).has_value();
  }
  return false;  // deprecated group wire types (3, 4) or reserved values
}

}  // namespace

bool encode_cast_frame(const CastMessage& message, ByteBuffer& out) {
  // The body is written straight after room for its length, which is filled in after: no
  // buffer of its own (a frame kept from message to message then costs nothing a message).
  constexpr std::size_t kFieldsRoom = 32;  // tags and lengths
  const std::size_t start = out.size();
  out.reserve(start + kCastFrameHeaderSize + message.source_id.size() + message.destination_id.size() +
              message.name_space.size() + message.payload_utf8.size() + message.payload_binary.size() +
              kFieldsRoom);
  out.resize(start + kCastFrameHeaderSize);
  put_varint_field(out, Field::ProtocolVersion, kProtocolVersionCastV2);
  put_string_field(out, Field::SourceId, message.source_id);
  put_string_field(out, Field::DestinationId, message.destination_id);
  put_string_field(out, Field::Namespace, message.name_space);
  put_varint_field(out, Field::PayloadType, message.binary ? kPayloadTypeBinary : kPayloadTypeString);
  if (message.binary) {
    put_bytes_field(out, Field::PayloadBinary, message.payload_binary);
  } else {
    put_string_field(out, Field::PayloadUtf8, message.payload_utf8);
  }
  const std::size_t body = out.size() - start - kCastFrameHeaderSize;
  if (body > kMaxCastMessageSize) {
    out.resize(start);
    return false;
  }
  const auto length = static_cast<std::uint32_t>(body);
  constexpr unsigned kBitsPerByte = 8;
  constexpr std::uint32_t kByteMask = 0xFF;
  for (std::size_t index = 0; index < kCastFrameHeaderSize; ++index) {
    const auto shift = static_cast<unsigned>((kCastFrameHeaderSize - 1 - index) * kBitsPerByte);
    out.at(start + index) = static_cast<std::byte>((length >> shift) & kByteMask);
  }
  return true;
}

std::optional<CastMessage> decode_cast_message(std::span<const std::byte> body) {
  CastMessage message;
  if (!decode_cast_message(body, message)) {
    return std::nullopt;
  }
  return message;
}

bool decode_cast_message(std::span<const std::byte> body, CastMessage& message) {
  message.source_id.clear();
  message.destination_id.clear();
  message.name_space.clear();
  message.payload_utf8.clear();
  message.payload_binary.clear();
  message.binary = false;
  Seen seen;
  Reader reader(body);
  while (!reader.at_end()) {
    if (!decode_field(reader, message, seen)) {
      return false;
    }
  }
  return seen.complete();
}

void CastFrameAssembler::append(std::span<const std::byte> data) {
  // Drop what earlier next() calls consumed before growing the buffer.
  if (consumed_ > 0) {
    buffer_.erase(buffer_.begin(), std::next(buffer_.begin(), static_cast<std::ptrdiff_t>(consumed_)));
    consumed_ = 0;
  }
  buffer_.insert(buffer_.end(), data.begin(), data.end());
}

CastFrameAssembler::Result CastFrameAssembler::next(ByteBuffer& body) {
  const std::span<const std::byte> pending = std::span<const std::byte>(buffer_).subspan(consumed_);
  if (pending.size() < kCastFrameHeaderSize) {
    return Result::NeedMore;
  }
  constexpr unsigned kBitsPerByte = 8;
  std::size_t length = 0;
  for (const std::byte value : pending.first(kCastFrameHeaderSize)) {
    length = (length << kBitsPerByte) | std::to_integer<std::size_t>(value);
  }
  if (length > kMaxCastMessageSize) {
    return Result::Invalid;
  }
  if (pending.size() - kCastFrameHeaderSize < length) {
    return Result::NeedMore;
  }
  const std::span<const std::byte> frame = pending.subspan(kCastFrameHeaderSize, length);
  body.assign(frame.begin(), frame.end());
  consumed_ += kCastFrameHeaderSize + length;
  return Result::Frame;
}

}  // namespace foc
