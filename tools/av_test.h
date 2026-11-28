// A test stream made the way the plugin will make its cast: pictures through the
// plugin's own H.264 encoder, a tone as lossless audio, both through the plugin's
// own muxer. Made for checking sync by eye and ear: once a second the picture
// flashes and a bar starts across it, and at the same instant a short beep sounds.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace foc::tools {

inline constexpr std::uint32_t kAvTestWidth = 1280;
inline constexpr std::uint32_t kAvTestHeight = 720;
inline constexpr std::uint32_t kAvTestRate = 60;
inline constexpr std::uint32_t kAvTestSeconds = 10;
inline constexpr std::uint32_t kAvTestKbps = 6000;

struct AvTestSpec {
  std::uint32_t width = kAvTestWidth;
  std::uint32_t height = kAvTestHeight;
  std::uint32_t frames_per_second = kAvTestRate;
  std::uint32_t seconds = kAvTestSeconds;
  std::uint32_t kbps = kAvTestKbps;
};

// Writes the stream to `path`. Returns an empty string, or what went wrong.
[[nodiscard]] std::string write_av_test(std::string_view path, const AvTestSpec& spec);

}  // namespace foc::tools
