// The ceiling a picture stream is held to (core/video/encode/level_limits.h): the limit of
// the lowest codec level its size and rate fit, and four fifths of that. Found wanting on
// a real cast (2026-12-02): "quality" mode with nothing bounding the bitrate sent a
// Chromecast Ultra 85 Mbit/s of 2160p60 HEVC, twice what that level allows, and the whole
// stream - sound too - played at half speed.
#include <array>
#include <cstddef>
#include <cstdint>

#include "core/cast/device_levels.h"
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

FOC_TEST(no_level_holds_a_stream_above_what_a_cast_device_took) {
  // H.264's levels from 5 allow 135 and 240 Mbit/s: 2160p60 H.264 (5.2) was "held to 192"
  // (the user, 2026-12-06). Now the most a Cast device has played, whatever the codec.
  FOC_CHECK(ceiling_kbps(kH264, 3840, 2160, 60) == foc::video::kMostStreamKbps);
  FOC_CHECK(ceiling_kbps(kH264, 1920, 1080, 60, 52) == foc::video::kMostStreamKbps);
  // HEVC told 5.2 at 2160p60: four fifths of 60 - the 48 the Chromecast Ultra played.
  FOC_CHECK(ceiling_kbps(kHevc, 3840, 2160, 60, 156) == 48000);
  // Below the bound nothing moved: 5.1's 32, H.264 1080p60's 40.
  FOC_CHECK(ceiling_kbps(kHevc, 3840, 2160, 60, 153) == 32000);
  FOC_CHECK(ceiling_kbps(kH264, 1920, 1080, 60) == 40000);
}

FOC_TEST(auto_tells_a_known_device_its_level_and_any_other_the_lowest_that_fits) {
  using foc::cast::level_to_tell;
  using foc::video::level_for;
  // A Chromecast Ultra, HEVC: 5.2 (played, 2026-12-06), so 48 Mbit/s instead of 32.
  const std::uint32_t ultra = level_to_tell(kHevc, "Chromecast Ultra", 0);
  FOC_CHECK(level_for(kHevc, 3840, 2160, 60, ultra).idc == 156);
  FOC_CHECK(ceiling_kbps(kHevc, 3840, 2160, 60, ultra) == 48000);
  // Its H.264 is listed to 4.2: a 2160p60 picture still needs 5.2 (never told less).
  FOC_CHECK(level_for(kH264, 3840, 2160, 60, level_to_tell(kH264, "Chromecast Ultra", 0)).idc == 52);
  // Any other device: the lowest that fits, as before.
  FOC_CHECK(level_to_tell(kHevc, "Google Nest Hub", 0) == 0);
  FOC_CHECK(level_for(kHevc, 3840, 2160, 60, level_to_tell(kHevc, "", 0)).idc == 153);
  // A level chosen on the Codec page is the one told, whatever the device.
  FOC_CHECK(level_to_tell(kHevc, "Chromecast Ultra", 153) == 153);
}

FOC_TEST(a_known_device_is_held_to_its_own_level_s_bits_whatever_the_picture_needs) {
  using foc::cast::device_ceiling_kbps;
  // 2160p60 H.264 needs 5.2; the Ultra is listed to 4.2 (50 Mbit/s): held to 40, not 48 -
  // it played simple pictures there and dropped the session on others (the user, 2026-12-06).
  FOC_CHECK(device_ceiling_kbps(kH264, "Chromecast Ultra", 3840, 2160, 60, 0) == 40000);
  // Its HEVC: 5.2's 48 (what it played); told 5.1, 5.1's 32.
  FOC_CHECK(device_ceiling_kbps(kHevc, "Chromecast Ultra", 3840, 2160, 60, 156) == 48000);
  FOC_CHECK(device_ceiling_kbps(kHevc, "Chromecast Ultra", 3840, 2160, 60, 153) == 32000);
  // A device not known: the level's ceiling alone.
  FOC_CHECK(device_ceiling_kbps(kH264, "XK03H", 3840, 2160, 60, 0) == foc::video::kMostStreamKbps);
  FOC_CHECK(device_ceiling_kbps(kHevc, "", 3840, 2160, 60, 0) == 32000);
}

}  // namespace
