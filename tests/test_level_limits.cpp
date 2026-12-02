// The ceiling a picture stream is held to (core/video/encode/level_limits.h): the limit of
// the lowest codec level its size and rate fit, and four fifths of that. Found wanting on
// a real cast (2026-12-02): "quality" mode with nothing bounding the bitrate sent a
// Chromecast Ultra 85 Mbit/s of 2160p60 HEVC, twice what that level allows, and the whole
// stream - sound too - played at half speed.
#include <array>
#include <cstddef>
#include <cstdint>

#include "core/video/encode/level_limits.h"
#include "testing.h"

namespace {

using foc::video::ceiling_kbps;
using foc::video::level_limit_kbps;

constexpr bool kHevc = true;
constexpr bool kH264 = false;

FOC_TEST(a_stream_s_level_is_the_lowest_its_size_and_rate_fit) {
  // HEVC, main tier: 2160p60 is level 5.1 (40 Mbit/s), 2160p30 level 5 (25), 1080p60
  // level 4.1 (20), 1080p30 level 4 (12), 720p30 level 3.1 (10).
  FOC_CHECK(level_limit_kbps(kHevc, 3840, 2160, 60) == 40000);
  FOC_CHECK(level_limit_kbps(kHevc, 3840, 2160, 30) == 25000);
  FOC_CHECK(level_limit_kbps(kHevc, 1920, 1080, 60) == 20000);
  FOC_CHECK(level_limit_kbps(kHevc, 1920, 1080, 30) == 12000);
  FOC_CHECK(level_limit_kbps(kHevc, 1280, 720, 30) == 10000);
  // H.264: 1080p60 is level 4.2 (50 Mbit/s), 1080p30 level 4 (20), 720p60 level 3.2 (20),
  // 720p30 level 3.1 (14). (1080 rows are 68 macroblocks: 1088 lines.)
  FOC_CHECK(level_limit_kbps(kH264, 1920, 1080, 60) == 50000);
  FOC_CHECK(level_limit_kbps(kH264, 1920, 1080, 30) == 20000);
  FOC_CHECK(level_limit_kbps(kH264, 1280, 720, 60) == 20000);
  FOC_CHECK(level_limit_kbps(kH264, 1280, 720, 30) == 14000);
}

FOC_TEST(the_ceiling_is_under_the_level_s_limit_and_never_nothing) {
  // What the user's cast was: 2160p60 HEVC - 32 Mbit/s, where 85 was made.
  FOC_CHECK(ceiling_kbps(kHevc, 3840, 2160, 60) == 32000);
  FOC_CHECK(ceiling_kbps(kHevc, 1920, 1080, 60) == 16000);
  FOC_CHECK(ceiling_kbps(kH264, 1920, 1080, 60) == 40000);
  // The usual setting (8000 kbit/s at 1080p60) is under its ceiling in both codecs: a
  // ceiling must not touch what worked.
  constexpr std::uint32_t kUsual = 8000;
  FOC_CHECK(ceiling_kbps(kH264, 1920, 1080, 60) > kUsual && ceiling_kbps(kHevc, 1920, 1080, 60) > kUsual);
  // Any size and rate has one: more for more, never nothing, and nothing odd at the
  // table's ends (a picture too large for every level: the last level's).
  constexpr std::array<std::uint32_t, 6> kWidths{320, 1280, 1920, 2560, 3840, 16000};
  constexpr std::array<std::uint32_t, 6> kHeights{180, 720, 1080, 1440, 2160, 9000};
  for (const bool hevc : {kHevc, kH264}) {
    std::uint32_t before = 0;
    for (std::size_t size = 0; size < kWidths.size(); ++size) {
      const std::uint32_t slow = ceiling_kbps(hevc, kWidths.at(size), kHeights.at(size), 30);
      const std::uint32_t fast = ceiling_kbps(hevc, kWidths.at(size), kHeights.at(size), 60);
      FOC_CHECK(slow > 0 && fast >= slow && slow >= before);
      FOC_CHECK(fast < level_limit_kbps(hevc, kWidths.at(size), kHeights.at(size), 60));
      before = slow;
    }
  }
  FOC_CHECK(ceiling_kbps(kHevc, 0, 0, 0) > 0);
}

}  // namespace
