// A test stream made the way the plugin will make its cast: pictures through the
// plugin's own H.264 encoder, a tone as lossless audio, both through the plugin's
// own muxer. Made for checking sync by eye and ear: once a second the picture
// flashes and a bar starts across it, and at the same instant a short beep sounds.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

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

// The pattern itself, for whoever makes the stream piece by piece: picture `number`
// into `picture` (width x height pixels), and the sound's value (-1..1) at a frame
// of 44.1 kHz audio.
inline constexpr std::uint32_t kAvTestSampleRate = 44100;
void draw_av_test(std::vector<std::uint32_t>& picture, const AvTestSpec& spec, std::uint32_t number);
[[nodiscard]] double av_test_sample(std::uint64_t frame) noexcept;

// Writes the stream to `path`. Returns an empty string, or what went wrong.
[[nodiscard]] std::string write_av_test(std::string_view path, const AvTestSpec& spec);

}  // namespace foc::tools
