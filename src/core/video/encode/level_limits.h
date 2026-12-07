// The most bits a second a picture stream may carry: its codec level's own limit.
//
// A decoder is built to a level: so many pixels a picture, so many a second, and so many
// bits a second (and a buffer of about a second of them). A stream over its level's
// bitrate is one a device need not be able to play - and a Chromecast Ultra does not:
// 2026-12-02, the user's cast, "quality" 90 at 2160p60 HEVC with nothing bounding the
// bitrate made about 85 Mbit/s; the device took about 46, the whole stream - sound
// too - ran at 0.54 of its speed, and the device stopped to buffer every second and a
// half. The level for 2160p60 HEVC allows 40.
//
// So every stream is told its level (the encoder writes it into the stream, and a decoder
// reads from it what it must handle), and gets a ceiling in every rate mode: a share of
// the limit of the level it is told - by default the lowest its size and rate fit (main
// tier for HEVC; the base figure for H.264, which its High profile may exceed by a
// quarter - not counted on) - and never more than a Cast device has been seen to take.
// Telling an encoder the level does not make it keep to the level's bitrate (it writes
// the number; what it spends is its rate control's): the ceiling is set as well.
#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace foc::video {

// One level: its number as the stream writes it (level_idc: H.264 the level times ten,
// HEVC times thirty - the values of Media Foundation's eAVEncH264VLevel and
// eAVEncH265VLevel), the largest picture (luma samples for HEVC, macroblocks for H.264),
// the most of those a second, and the most kbit/s.
struct LevelLimit {
  std::uint32_t idc = 0;
  std::uint64_t picture = 0;
  std::uint64_t a_second = 0;
  std::uint32_t kbps = 0;
};

// HEVC, main tier (levels 3.1, 4, 4.1, 5, 5.1, 5.2, 6, 6.1, 6.2): luma samples.
inline constexpr std::array<LevelLimit, 9> kHevcLevels{{{.idc = 93, .picture = 983'040, .a_second = 33'177'600, .kbps = 10'000},
                                                        {.idc = 120, .picture = 2'228'224, .a_second = 66'846'720, .kbps = 12'000},
                                                        {.idc = 123, .picture = 2'228'224, .a_second = 133'693'440, .kbps = 20'000},
                                                        {.idc = 150, .picture = 8'912'896, .a_second = 267'386'880, .kbps = 25'000},
                                                        {.idc = 153, .picture = 8'912'896, .a_second = 534'773'760, .kbps = 40'000},
                                                        {.idc = 156, .picture = 8'912'896, .a_second = 1'069'547'520, .kbps = 60'000},
                                                        {.idc = 180, .picture = 35'651'584, .a_second = 1'069'547'520, .kbps = 60'000},
                                                        {.idc = 183, .picture = 35'651'584, .a_second = 2'139'095'040, .kbps = 120'000},
                                                        {.idc = 186, .picture = 35'651'584, .a_second = 4'278'190'080, .kbps = 240'000}}};

// H.264 (levels 3.1, 3.2, 4, 4.1, 4.2, 5, 5.1, 5.2): macroblocks of 16 by 16.
inline constexpr std::array<LevelLimit, 8> kH264Levels{{{.idc = 31, .picture = 3'600, .a_second = 108'000, .kbps = 14'000},
                                                        {.idc = 32, .picture = 5'120, .a_second = 216'000, .kbps = 20'000},
                                                        {.idc = 40, .picture = 8'192, .a_second = 245'760, .kbps = 20'000},
                                                        {.idc = 41, .picture = 8'192, .a_second = 245'760, .kbps = 50'000},
                                                        {.idc = 42, .picture = 8'704, .a_second = 522'240, .kbps = 50'000},
                                                        {.idc = 50, .picture = 22'080, .a_second = 589'824, .kbps = 135'000},
                                                        {.idc = 51, .picture = 36'864, .a_second = 983'040, .kbps = 240'000},
                                                        {.idc = 52, .picture = 36'864, .a_second = 2'073'600, .kbps = 240'000}}};

// The lowest level a picture of this size at this rate fits: what a decoder that plays
// such a stream at all must handle. A picture beyond every level in the table gets the
// last one.
[[nodiscard]] constexpr const LevelLimit& level_of(bool hevc, std::uint32_t width, std::uint32_t height,
                                                   std::uint32_t frames_per_second) noexcept {
  constexpr std::uint64_t kMacroblock = 16;
  const std::uint64_t picture = hevc ? std::uint64_t{width} * height
                                     : ((width + kMacroblock - 1) / kMacroblock) *
                                           ((height + kMacroblock - 1) / kMacroblock);
  const std::uint64_t a_second = picture * frames_per_second;
  if (hevc) {
    for (const LevelLimit& level : kHevcLevels) {
      if (picture <= level.picture && a_second <= level.a_second) {
        return level;
      }
    }
    return kHevcLevels.back();
  }
  for (const LevelLimit& level : kH264Levels) {
    if (picture <= level.picture && a_second <= level.a_second) {
      return level;
    }
  }
  return kH264Levels.back();
}

// A level by its number (level_idc); none if the table has no such level.
[[nodiscard]] constexpr const LevelLimit* level_by_idc(bool hevc, std::uint32_t idc) noexcept {
  for (const LevelLimit& level : hevc ? std::span<const LevelLimit>(kHevcLevels) : std::span<const LevelLimit>(kH264Levels)) {
    if (level.idc == idc) {
      return &level;
    }
  }
  return nullptr;
}

// The level a stream is told: `wanted` (a level_idc; 0: none - the Codec page's "Auto")
// when it is at least the lowest the picture fits, else that lowest. A higher one lets a
// stream carry more (2160p60 HEVC: 5.1 40 Mbit/s, 5.2 60) of a device whose decoder takes
// it - the user, 2026-12-06: "I am curious if I can cast Level 5.2 to this thing".
[[nodiscard]] constexpr const LevelLimit& level_for(bool hevc, std::uint32_t width, std::uint32_t height,
                                                    std::uint32_t frames_per_second, std::uint32_t wanted) noexcept {
  const LevelLimit& lowest = level_of(hevc, width, height, frames_per_second);
  const LevelLimit* asked = wanted != 0 ? level_by_idc(hevc, wanted) : nullptr;
  return asked != nullptr && asked->idc >= lowest.idc ? *asked : lowest;
}

// A level's number as people write it: 5.1 (HEVC's level_idc is the level times thirty,
// H.264's times ten).
struct LevelName {
  std::uint32_t major = 0;
  std::uint32_t minor = 0;
};
[[nodiscard]] constexpr LevelName level_name(bool hevc, std::uint32_t idc) noexcept {
  constexpr std::uint32_t kHevcScale = 30;
  constexpr std::uint32_t kHevcMinor = 3;
  constexpr std::uint32_t kH264Scale = 10;
  return hevc ? LevelName{.major = idc / kHevcScale, .minor = (idc % kHevcScale) / kHevcMinor}
              : LevelName{.major = idc / kH264Scale, .minor = idc % kH264Scale};
}

// Its limit, in kbit/s.
[[nodiscard]] constexpr std::uint32_t level_limit_kbps(bool hevc, std::uint32_t width, std::uint32_t height,
                                                       std::uint32_t frames_per_second,
                                                       std::uint32_t wanted = 0) noexcept {
  return level_for(hevc, width, height, frames_per_second, wanted).kbps;
}

// The most kbit/s a stream is held to whatever its level allows. H.264's levels from 5
// allow 135 and 240 Mbit/s - figures for discs and broadcast, not for a Cast device on a
// home network (the user, 2026-12-06, at H.264 2160p60: "held to 192"; "adjust the Level
// stuff for H264 vs HEVC"). 48: the most a Cast device has played - a Chromecast Ultra,
// HEVC told 5.2, a minute at quality 100 without buffering (2026-12-06); asked for 85 on
// 2026-12-02 it took about 46 and stalled.
inline constexpr std::uint32_t kMostStreamKbps = 48'000;

// The ceiling a stream is held to: four fifths of its level's limit - the limit is what
// a decoder must take, not what a device and its network take at ease, and a second's
// bits are never exactly what was asked - and never above kMostStreamKbps.
[[nodiscard]] constexpr std::uint32_t ceiling_kbps(bool hevc, std::uint32_t width, std::uint32_t height,
                                                   std::uint32_t frames_per_second, std::uint32_t wanted = 0) noexcept {
  constexpr std::uint32_t kShare = 4;
  constexpr std::uint32_t kOf = 5;
  const std::uint32_t share = (level_limit_kbps(hevc, width, height, frames_per_second, wanted) / kOf) * kShare;
  return share < kMostStreamKbps ? share : kMostStreamKbps;
}

}  // namespace foc::video
