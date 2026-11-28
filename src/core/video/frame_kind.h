// What kind of frame an encoder produced, read from the frame itself.
//
// Some encoders say (Microsoft's software encoder labels every output); Intel's do
// not. The answer is in the first few bytes of each frame, so this reads it there:
// no decoder, no external tool.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "encoder_catalog.h"

namespace foc::video {

enum class FrameKind : std::uint8_t {
  Unknown,       // not recognised (or not a picture at all)
  Key,           // a decoder can start here
  Intra,         // coded without reference to other frames, but not a starting point
  Predicted,     // P: predicted from earlier frames
  Bidirectional  // B: may use two references
};

[[nodiscard]] std::string_view frame_kind_name(FrameKind kind) noexcept;

// `frame` is one encoded picture as the encoder hands it over: its units separated
// by start codes (00 00 01), parameter sets and other non-picture units allowed in
// front. For HEVC the common case is assumed that the stream uses no extra
// slice-header bits; a stream that does reads as Unknown or mislabelled P/B, never
// as a crash.
[[nodiscard]] FrameKind classify_frame(Codec codec, std::span<const std::byte> frame) noexcept;

}  // namespace foc::video
