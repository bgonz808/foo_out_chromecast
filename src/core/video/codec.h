// Which video codec a picture stream is in.
#pragma once

#include <cstdint>

namespace foc::video {

// H.264 plays on every Chromecast; HEVC (H.265) on those that decode it (Chromecast
// Ultra, Chromecast with Google TV, TVs with Cast built in), at about half the bitrate
// for the same picture.
enum class Codec : std::uint8_t { H264, Hevc };

}  // namespace foc::video
