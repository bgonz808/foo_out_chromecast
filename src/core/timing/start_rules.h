// The rules of a start and of the device's buffer after it, as plain reckoning (so
// that they can be tested without a device):
//
// enough_to_play - when a stream loaded paused may be told to play. A device told to
//   play on too little begins, and stops to buffer again at once. Measured on a
//   Chromecast Ultra (2026-11-30): told to play on two seconds of sound while the
//   picture - made behind the sound at a start - stood at 1.3 s, it stalled in half of
//   the starts. What it goes by, with a picture, is bytes: see kPictureStartBytes.
//
// ramped_lead_ms - how far ahead of its playing position the device is kept. A stream
//   that begins playback anew (a start, a seek, a skip) begins shallow and deepens
//   while playback stays steady: who has just sought is likely to seek again, and every
//   seek throws away all the device holds ahead (20 s of it, measured: 1200 frames at
//   1080p60); who lets it play is likely to go on, and then the depth is what carries
//   the network's stumbles.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>

namespace foc::start_rules {

// What has been delivered to the device of a stream (the sends through): ms of it, and
// bytes.
struct Delivered {
  std::uint64_t sound_ms = 0;
  std::optional<std::uint64_t> picture_ms;  // none: the stream has no picture
  std::uint64_t bytes = 0;
};

// With a picture the device goes by bytes, not by seconds (forty-three starts on a
// Chromecast Ultra, 2026-11-30, 1080p60 H.264 at 4 and 8 Mbit/s and 2160p60 HEVC at 20:
// holding under 2 MB when it began to play it stalled in 14 of 20 starts, holding 2 to
// 2.5 MB in 3 of 13, holding 3 MB or more in none of 9 - whatever seconds those were).
inline constexpr std::uint64_t kPictureStartBytes = 3'000'000;
inline constexpr std::uint64_t kPictureStartMs = 1000;  // and never on less than this of both

// Whether that is enough for "play". Sound alone: `wanted_ms` of it. With a picture:
// `wanted_bytes` of the stream, and kPictureStartMs of sound and of picture both.
[[nodiscard]] constexpr bool enough_to_play(const Delivered& delivered, std::uint64_t wanted_ms,
                                            std::uint64_t wanted_bytes = kPictureStartBytes) noexcept {
  if (!delivered.picture_ms) {
    return delivered.sound_ms >= wanted_ms;
  }
  return delivered.bytes >= wanted_bytes && std::min(delivered.sound_ms, *delivered.picture_ms) >= kPictureStartMs;
}

inline constexpr std::uint32_t kRampStartMs = 5000;        // the lead a new start begins with
inline constexpr std::chrono::seconds kRampAfter{8};       // steady this long before it deepens
// The lead on its way to `target_ms`: `steady` is how long playback has gone on since
// the stream began (none: not playing yet). Then a second deeper for every second played.
[[nodiscard]] constexpr std::uint32_t ramped_lead_ms(std::uint32_t target_ms,
                                                     std::optional<std::chrono::milliseconds> steady) noexcept {
  if (target_ms <= kRampStartMs) {
    return target_ms;
  }
  if (!steady || *steady <= kRampAfter) {
    return kRampStartMs;
  }
  const std::int64_t grown = (*steady - std::chrono::duration_cast<std::chrono::milliseconds>(kRampAfter)).count();
  return static_cast<std::uint32_t>(std::min<std::int64_t>(target_ms, static_cast<std::int64_t>(kRampStartMs) + grown));
}

}  // namespace foc::start_rules
