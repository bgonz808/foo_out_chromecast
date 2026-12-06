// CASTV2 wire format.
//
// Every message on a Cast control channel is a 4-byte big-endian length followed by
// one protobuf-encoded `CastMessage`:
//
//   message CastMessage {
//     required ProtocolVersion protocol_version = 1;  // CASTV2_1_0 = 0
//     required string source_id      = 2;
//     required string destination_id = 3;
//     required string namespace      = 4;
//     required PayloadType payload_type = 5;          // STRING = 0, BINARY = 1
//     optional string payload_utf8   = 6;
//     optional bytes  payload_binary = 7;
//   }
//
// The message is small and frozen, so it is encoded and decoded by hand here rather
// than through protobuf + protoc.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace foc {

using ByteBuffer = std::vector<std::byte>;

struct CastMessage {
  std::string source_id;
  std::string destination_id;
  std::string name_space;
  // Text payload (JSON). Used when `binary` is false.
  std::string payload_utf8;
  // Binary payload. Used when `binary` is true.
  ByteBuffer payload_binary;
  bool binary = false;

  bool operator==(const CastMessage&) const = default;
};

// TCP port of a Cast device's control channel (speaker groups use other ports,
// which discovery reports).
inline constexpr std::uint16_t kDefaultCastPort = 8009;

// The protocol caps a message body at 64 KiB.
inline constexpr std::size_t kMaxCastMessageSize = 65536;
inline constexpr std::size_t kCastFrameHeaderSize = 4;

// Serializes `message` as one frame (length prefix + body), appended to `out`.
// Returns false, leaving `out` untouched, if the body would exceed the size cap.
[[nodiscard]] bool encode_cast_frame(const CastMessage& message, ByteBuffer& out);

// Decodes one message body (without the length prefix). Unknown fields are skipped.
// Returns nullopt for malformed input or when a required field is missing.
[[nodiscard]] std::optional<CastMessage> decode_cast_message(std::span<const std::byte> body);
// The same into `message`, its fields assigned over (their room reused: a session decodes
// every message the device sends into one it keeps). False: malformed, `message` unspecified.
[[nodiscard]] bool decode_cast_message(std::span<const std::byte> body, CastMessage& message);

// Reassembles frames from an arbitrary chunking of the byte stream.
class CastFrameAssembler {
 public:
  enum class Result : std::uint8_t {
    Frame,     // `body` holds one complete message body
    NeedMore,  // no complete frame buffered yet
    Invalid    // stream is corrupt (oversized frame); the connection must be dropped
  };

  void append(std::span<const std::byte> data);

  // Extracts the next complete frame body, if any.
  [[nodiscard]] Result next(ByteBuffer& body);

 private:
  ByteBuffer buffer_;
  std::size_t consumed_ = 0;
};

}  // namespace foc
