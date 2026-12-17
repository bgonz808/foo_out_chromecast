// The codec level a Cast device's decoder is known to take, by the model it advertises
// (the "md" of its mDNS record: "Chromecast Ultra"). Nothing a sender can ask a device
// says what it decodes - its capability bits say video out or not, its statuses nothing
// of codecs - so the figures are Google's list ("Supported Media for Google Cast",
// developers.google.com/cast/docs/media) and what was tried on a device.
//
// The Codec page's "Auto" level tells a stream for a known device its level (more room
// for the bits: 2160p60 HEVC at 5.2 is held to 48 Mbit/s instead of 32 at 5.1 - the user,
// 2026-12-06: "Increase the headroom when on a known high class device, like Ultra");
// for any other device the lowest its size and rate fit, as before.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include "core/video/encode/level_limits.h"

namespace foc::cast {

struct DeviceLevels {
  std::string_view model;  // as advertised
  std::uint32_t h264 = 0;  // level_idc (the level times ten); 0: not known
  std::uint32_t hevc = 0;  // level_idc (the level times thirty); 0: none, or not known
};

inline constexpr std::array<DeviceLevels, 1> kKnownDevices{{
    // Listed for H.264 High to 4.2 and HEVC Main to 5.1; HEVC told 5.2 at 2160p60, held to
    // 48 Mbit/s, played a minute at quality 100 without buffering (2026-12-06).
    {.model = "Chromecast Ultra", .h264 = 42, .hevc = 156},
}};

// The level known for this model and codec (a level_idc); 0: none known.
[[nodiscard]] constexpr std::uint32_t known_level(bool hevc, std::string_view model) noexcept {
  for (const DeviceLevels& device : kKnownDevices) {
    if (device.model == model) {
      return hevc ? device.hevc : device.h264;
    }
  }
  return 0;
}

// The most kbit/s a stream to this device is held to: its level's ceiling (level_limits.h),
// and for a known device never more than four fifths of what the device's own level for
// the codec allows. A picture may need a higher level than a device is listed for and
// still play - 2160p60 H.264 is 5.2, the Chromecast Ultra's H.264 is 4.2 - but not at the
// bits that higher level would let it carry (the user, 2026-12-06: H.264 2160p60 on the
// Ultra "holds up on simpler visualizer ... Did eventually drop the session ... Maybe
// stricter limits on bitrate"). `level` is the one told (0: the lowest that fits).
[[nodiscard]] constexpr std::uint32_t device_ceiling_kbps(bool hevc, std::string_view model,
                                                          std::uint32_t width, std::uint32_t height,
                                                          std::uint32_t frames_per_second,
                                                          std::uint32_t level) noexcept {
  const std::uint32_t by_level = video::ceiling_kbps(hevc, width, height, frames_per_second, level);
  const video::LevelLimit* own = video::level_by_idc(hevc, known_level(hevc, model));
  if (own == nullptr) {
    return by_level;
  }
  constexpr std::uint32_t kShare = 4;
  constexpr std::uint32_t kOf = 5;
  const std::uint32_t by_device = (own->kbps / kOf) * kShare;
  return by_device < by_level ? by_device : by_level;
}

// The level a stream to this device is to be told: the one chosen (`chosen`, a level_idc),
// or, for "Auto" (0), the level known for the device - 0 still when none is (the lowest
// that fits: level_limits.h's level_for).
[[nodiscard]] constexpr std::uint32_t level_to_tell(bool hevc, std::string_view model,
                                                    std::uint32_t chosen) noexcept {
  return chosen != 0 ? chosen : known_level(hevc, model);
}

}  // namespace foc::cast
