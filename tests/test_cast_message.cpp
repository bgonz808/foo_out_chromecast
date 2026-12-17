#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <span>
#include <string>

#include "core/cast_message.h"
#include "core/diagnostics/own_heap.h"
#include "testing.h"

namespace {

using foc::ByteBuffer;
using foc::CastFrameAssembler;
using foc::CastMessage;

CastMessage ping() {
  CastMessage message;
  message.source_id = "sender-0";
  message.destination_id = "receiver-0";
  message.name_space = "urn:x-cast:com.google.cast.tp.heartbeat";
  message.payload_utf8 = R"({"type":"PING"})";
  return message;
}

ByteBuffer bytes(std::initializer_list<unsigned> values) {
  ByteBuffer out;
  std::ranges::transform(values, std::back_inserter(out),
                         [](unsigned value) { return static_cast<std::byte>(value); });
  return out;
}

FOC_TEST(cast_frame_has_expected_wire_layout) {
  ByteBuffer frame;
  FOC_CHECK(foc::encode_cast_frame(ping(), frame));
  // 4-byte big-endian length, then: field 1 varint 0, field 2 "sender-0" ...
  const std::size_t body_size = frame.size() - foc::kCastFrameHeaderSize;
  FOC_CHECK(frame[0] == std::byte{0} && frame[1] == std::byte{0} && frame[2] == std::byte{0});
  FOC_CHECK(std::to_integer<std::size_t>(frame[3]) == body_size);
  const ByteBuffer expected_prefix =
      bytes({0x08, 0x00, 0x12, 0x08, 's', 'e', 'n', 'd', 'e', 'r', '-', '0', 0x1A, 0x0A});
  FOC_CHECK(std::ranges::equal(std::span(frame).subspan(4, expected_prefix.size()), expected_prefix));
}

FOC_TEST(cast_message_round_trips) {
  ByteBuffer frame;
  FOC_CHECK(foc::encode_cast_frame(ping(), frame));
  FOC_CHECK(foc::decode_cast_message(std::span(frame).subspan(foc::kCastFrameHeaderSize)) == ping());

  CastMessage binary = ping();
  binary.binary = true;
  binary.payload_utf8.clear();
  binary.payload_binary = bytes({0, 1, 2, 0xFF});
  frame.clear();
  FOC_CHECK(foc::encode_cast_frame(binary, frame));
  FOC_CHECK(foc::decode_cast_message(std::span(frame).subspan(foc::kCastFrameHeaderSize)) == binary);
}

// Received messages decoded into one kept (as the session does): once it has held a message
// as large, the next asks the heap for nothing, and reads as decoded afresh.
FOC_TEST(cast_message_decoded_into_a_kept_one_reuses_its_room) {
  foc::CastMessage sent;
  sent.source_id = "receiver-0-with-a-name-longer-than-small";
  sent.destination_id = "sender-0-with-a-name-longer-than-small";
  sent.name_space = "urn:x-cast:com.google.cast.media";
  sent.payload_utf8 = std::string(300, 'x');
  foc::ByteBuffer frame;
  FOC_CHECK(foc::encode_cast_frame(sent, frame));
  const std::span<const std::byte> body =
      std::span<const std::byte>(frame).subspan(foc::kCastFrameHeaderSize);
  foc::CastMessage kept;
  FOC_CHECK(foc::decode_cast_message(body, kept));
  const std::uint64_t before = foc::own_heap::figures().allocations;
  for (int round = 0; round < 3; ++round) {
    FOC_CHECK(foc::decode_cast_message(body, kept));
  }
  FOC_CHECK_HEAP(foc::own_heap::figures().allocations - before == 0);
  FOC_CHECK(kept == sent);
}

FOC_TEST(cast_message_skips_unknown_fields) {
  ByteBuffer frame;
  FOC_CHECK(foc::encode_cast_frame(ping(), frame));
  ByteBuffer body(frame.begin() + 4, frame.end());
  // Unknown field 15: varint; field 16: fixed32; field 17: fixed64; field 18: bytes.
  const ByteBuffer extra =
      bytes({0x78, 0x05, 0x85, 0x01, 1, 2, 3, 4, 0x89, 0x01, 1, 2, 3, 4, 5, 6, 7, 8, 0x92, 0x01, 0x02, 9, 9});
  body.insert(body.end(), extra.begin(), extra.end());
  FOC_CHECK(foc::decode_cast_message(body) == ping());
}

FOC_TEST(cast_message_rejects_malformed_bodies) {
  ByteBuffer frame;
  FOC_CHECK(foc::encode_cast_frame(ping(), frame));
  const std::span<const std::byte> body = std::span(frame).subspan(4);
  // The payload is the last field and the only optional one: tag + length + text.
  const std::size_t payload_field = 2 + ping().payload_utf8.size();
  const std::size_t required_end = body.size() - payload_field;
  for (std::size_t length = 0; length < body.size(); ++length) {
    // A prefix is valid only where it ends exactly after the last required field;
    // anywhere else it is truncated mid-field or lacks a required field.
    FOC_CHECK(foc::decode_cast_message(body.first(length)).has_value() == (length == required_end));
  }
  const auto without_payload = foc::decode_cast_message(body.first(required_end));
  FOC_CHECK(without_payload.has_value() && without_payload->payload_utf8.empty());
  FOC_CHECK(
      !foc::decode_cast_message(bytes({0x12, 0xFF, 0xFF, 0xFF, 0xFF, 0x0F})).has_value());  // length overrun
  FOC_CHECK(
      !foc::decode_cast_message(bytes({0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01}))
           .has_value());                                           // varint too long
  FOC_CHECK(!foc::decode_cast_message(bytes({0x0B})).has_value());  // group wire type
}

// Sent messages framed into one kept frame (as the session does, 0.0.100): the body goes
// straight after its length, with no buffer of its own - once the frame has the room, a
// message asks the heap for nothing - and reads back as sent, after what the frame held.
FOC_TEST(cast_frame_encoded_into_a_kept_one_asks_the_heap_for_nothing) {
  CastMessage sent = ping();
  sent.destination_id = "transport-with-a-name-longer-than-small";
  sent.payload_utf8 = std::string(300, 'x');
  ByteBuffer frame;
  FOC_CHECK(foc::encode_cast_frame(sent, frame));
  const ByteBuffer first = frame;
  const std::uint64_t before = foc::own_heap::figures().allocations;
  for (int round = 0; round < 3; ++round) {
    frame.clear();
    FOC_CHECK(foc::encode_cast_frame(sent, frame));
  }
  FOC_CHECK_HEAP(foc::own_heap::figures().allocations - before == 0);
  FOC_CHECK(frame == first);
  ByteBuffer after = bytes({7, 7});
  FOC_CHECK(foc::encode_cast_frame(sent, after));
  FOC_CHECK(after.size() == 2 + first.size() && std::ranges::equal(std::span(after).subspan(2), first));
  FOC_CHECK(foc::decode_cast_message(std::span(after).subspan(2 + foc::kCastFrameHeaderSize)) == sent);
}

FOC_TEST(cast_frame_rejects_oversized_message) {
  CastMessage big = ping();
  big.payload_utf8.assign(foc::kMaxCastMessageSize + 1, 'x');
  ByteBuffer frame = bytes({1});
  FOC_CHECK(!foc::encode_cast_frame(big, frame));
  FOC_CHECK(frame.size() == 1);
}

FOC_TEST(frame_assembler_handles_arbitrary_chunking) {
  ByteBuffer stream;
  FOC_CHECK(foc::encode_cast_frame(ping(), stream));
  CastMessage second = ping();
  second.payload_utf8 = R"({"type":"PONG"})";
  FOC_CHECK(foc::encode_cast_frame(second, stream));

  for (const std::size_t chunk : {std::size_t{1}, std::size_t{3}, std::size_t{7}, stream.size()}) {
    CastFrameAssembler assembler;
    std::vector<CastMessage> messages;
    ByteBuffer body;
    for (std::size_t offset = 0; offset < stream.size(); offset += chunk) {
      assembler.append(std::span(stream).subspan(offset, std::min(chunk, stream.size() - offset)));
      while (assembler.next(body) == CastFrameAssembler::Result::Frame) {
        messages.push_back(foc::test::value_or_fail(foc::decode_cast_message(body)));
      }
    }
    FOC_CHECK(messages.size() == 2);
    FOC_CHECK(messages.size() == 2 && messages[0] == ping() && messages[1] == second);
    FOC_CHECK(assembler.next(body) == CastFrameAssembler::Result::NeedMore);
  }
}

FOC_TEST(frame_assembler_flags_oversized_frames) {
  CastFrameAssembler assembler;
  assembler.append(bytes({0x00, 0x01, 0x00, 0x01}));  // 65537 bytes announced
  ByteBuffer body;
  FOC_CHECK(assembler.next(body) == CastFrameAssembler::Result::Invalid);
}

}  // namespace
