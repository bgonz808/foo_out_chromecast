// A synthetic H.264 test clip, made with the encoder that ships with Windows (Media
// Foundation). Used by cast_probe to find out which resolutions, frame rates,
// profiles and B-frame settings a device really plays.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace foc::tools {

enum class H264Profile : std::uint8_t { Baseline, Main, High };

inline constexpr std::uint32_t kDefaultVideoWidth = 1280;
inline constexpr std::uint32_t kDefaultVideoHeight = 720;
inline constexpr std::uint32_t kDefaultVideoFps = 60;
inline constexpr std::uint32_t kDefaultVideoSeconds = 8;
inline constexpr std::uint32_t kDefaultVideoKbps = 5000;

struct VideoSpec {
  std::uint32_t width = kDefaultVideoWidth;
  std::uint32_t height = kDefaultVideoHeight;
  std::uint32_t fps = kDefaultVideoFps;
  std::uint32_t b_frames = 0;  // consecutive B-frames between reference frames
  std::uint32_t seconds = kDefaultVideoSeconds;
  std::uint32_t kbps = kDefaultVideoKbps;
  H264Profile profile = H264Profile::High;
  bool hardware = false;  // let Media Foundation use the GPU's encoder
};

[[nodiscard]] const char* profile_name(H264Profile profile) noexcept;

// Makes the clip as fragmented MP4 (playable while it downloads). The picture is a
// scrolling gradient with a bright bar that crosses the frame at a steady speed:
// dropped or repeated frames show as a stutter in the bar. Returns an empty string
// on success, otherwise what failed.
[[nodiscard]] std::string make_test_video(const VideoSpec& spec, std::vector<std::byte>& clip);

}  // namespace foc::tools
