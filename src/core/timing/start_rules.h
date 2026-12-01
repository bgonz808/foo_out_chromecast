// The rules of a start and of the device's buffer after it, as plain reckoning (so
// that they can be tested without a device):
//
// enough_to_play - when a stream loaded paused may be told to play. A device told to
//   play on too little begins, runs dry and stops to buffer again. Measured on a
//   Chromecast Ultra (2026-11-30): told to play on two seconds of sound while the
//   picture - made behind the sound at a start - stood at 1.3 s, it stalled in half of
//   the starts; with two seconds of both delivered, in none of twelve.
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

// What has been delivered to the device of a stream (the sends through), in ms of it.
struct Delivered {
  std::uint64_t sound_ms = 0;
  std::optional<std::uint64_t> picture_ms;  // none: the stream has no picture
};

// Whether that is enough for "play": `wanted_ms` of the sound and, with a picture, of
// the picture too.
[[nodiscard]] constexpr bool enough_to_play(const Delivered& delivered, std::uint64_t wanted_ms) noexcept {
  return std::min(delivered.sound_ms, delivered.picture_ms.value_or(delivered.sound_ms)) >= wanted_ms;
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
