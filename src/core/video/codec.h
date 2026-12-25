// Which video codec a picture stream is in.
#pragma once

#include <cstdint>

namespace foc::video {

// H.264 plays on every Chromecast; HEVC (H.265) on those that decode it (Chromecast
// Ultra, Chromecast with Google TV, TVs with Cast built in), at about half the bitrate
// for the same picture.
enum class Codec : std::uint8_t { H264, Hevc };

// A picture stream's bits per sample: 8, or 10 (HEVC Main10 only; the pictures themselves
// stay 8-bit until the last conversion before the encoder, whose 10-bit codes fall between
// the 8-bit steps - the user, 2026-12-24: "an 8b->10b step"). Apart from the codec: an
// HEVC stream is HEVC either way.
enum class Depth : std::uint8_t { Eight, Ten };

}  // namespace foc::video
