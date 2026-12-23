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

// With a picture: how far it has been made, sent or not, and how far the sound has been
// written - the picture can be made only as far as its sound (ms of each).
struct Made {
  std::uint64_t picture_ms = 0;
  std::uint64_t sound_written_ms = 0;
};

// With a picture the device goes by bytes, not by seconds (forty-three starts on a
// Chromecast Ultra, 2026-11-30, 1080p60 H.264 at 4 and 8 Mbit/s and 2160p60 HEVC at 20:
// holding under 2 MB when it began to play it stalled in 14 of 20 starts, holding 2 to
// 2.5 MB in 3 of 13, holding 3 MB or more in none of 9 - whatever seconds those were).
// Those were bytes handed to Windows. Counted as the device acknowledges them (0.0.113), the
// picture made ahead (kPictureStartAheadMs) and a plain one filled to the bytes, 2 MB began
// cleanly in all of 20 starts, 20 seeks and 20 track changes (2026-12-22/23, 2160p60 HEVC at
// 15 Mbit/s and 1080p60 H.264 at 8), a track change 0.13 s sooner than at 3 MB (median of 20
// pairs, 14 of them sooner).
inline constexpr std::uint64_t kPictureStartBytes = 2'000'000;
inline constexpr std::uint64_t kPictureStartMs = 1000;  // and never on less than this of both

// Another device may want more before it plays. One that stops to buffer within kStartStallWithin
// of being told to play (the Chromecast Ultra, told on too little: 0.25 s after it said it played,
// for 0.6-0.7 s) had too little: the next starts on it with a picture wait for kStepUpBytes more than
// that one had, up to kMostStepUpBytes, until kStepUpKept after its last such stall.
inline constexpr std::chrono::seconds kStartStallWithin{5};
inline constexpr std::uint64_t kStepUpBytes = 1'000'000;
inline constexpr std::uint64_t kMostStepUpBytes = 4'000'000;
inline constexpr std::chrono::minutes kStepUpKept{30};

class StartStepUp {
 public:
  using Clock = std::chrono::steady_clock;

  // What a start with a picture waits for: `base` (the bytes it waits for as set; 0: none), or
  // more after a start that stalled.
  [[nodiscard]] std::uint64_t wanted(std::uint64_t base, Clock::time_point now) const noexcept {
    if (base == 0 || !since_ || now - *since_ >= kStepUpKept) {
      return base;
    }
    return std::max(base, bytes_);
  }

  // A start that stopped to buffer right after it was told to play, on `had` bytes of the stream
  // delivered: what the next start waits for.
  std::uint64_t stalled(std::uint64_t base, std::uint64_t had, Clock::time_point now) noexcept {
    bytes_ = std::min(kMostStepUpBytes, std::max(wanted(base, now), had) + kStepUpBytes);
    since_ = now;
    return wanted(base, now);
  }

 private:
  std::uint64_t bytes_ = 0;
  std::optional<Clock::time_point> since_;
};

// How far ahead of where the device plays its picture must be made: a frame later than that
// could not be sent before the device reached it, and is given up (the picture pipeline's
// frames_given_up) - the frame before stays on screen. So a device that begins to play must
// find this much of the picture made, or the frames it then needs are given up in a row: at
// every start the encoder had not got there (2160p60 HEVC speed Better, ~80 pictures a
// second; the device told to play holding 1.3 s), a still of 0.7 s a second into the
// picture (the cast simulator, 2026-12-05; the user: "you see a second or so, then hiccup").
inline constexpr std::uint64_t kPictureMarginMs = 2000;
// And a quarter second more, so that the picture is not within reach of being held for
// time (the picture pipeline's keep_time) the moment the device begins: what a device must
// find made to begin (measured in the simulator: begun at the margin itself, a 0.15 s still
// followed).
inline constexpr std::uint64_t kPictureCushionMs = 250;
inline constexpr std::uint64_t kPictureStartAheadMs = kPictureMarginMs + kPictureCushionMs;
// The picture can be made only as far as the visualizer has its sound: up to what it reads
// past the time it draws (the Oscilloscope ~0.5 s) short of the sound written.
inline constexpr std::uint64_t kPictureShortOfSoundMs = 500;

// Whether that is enough for "play". Sound alone: `wanted_ms` of it. With a picture:
// `wanted_bytes` of the stream, kPictureStartMs of sound and of picture both delivered, and
// - when `made` is known - the picture made kPictureStartAheadMs ahead (or as far as the
// sound written lets it).
[[nodiscard]] constexpr bool enough_to_play(const Delivered& delivered, std::uint64_t wanted_ms,
                                            std::uint64_t wanted_bytes = kPictureStartBytes,
                                            std::optional<Made> made = std::nullopt) noexcept {
  if (!delivered.picture_ms) {
    return delivered.sound_ms >= wanted_ms;
  }
  if (made) {
    const std::uint64_t can_make =
        made->sound_written_ms > kPictureShortOfSoundMs ? made->sound_written_ms - kPictureShortOfSoundMs : 0;
    if (made->picture_ms < std::min(kPictureStartAheadMs, can_make)) {
      return false;
    }
  }
  return delivered.bytes >= wanted_bytes &&
         std::min(delivered.sound_ms, *delivered.picture_ms) >= kPictureStartMs;
}

inline constexpr std::uint32_t kRampStartMs = 5000;   // the lead a new start begins with
inline constexpr std::chrono::seconds kRampAfter{8};  // steady this long before it deepens
// The lead on its way to `target_ms`: `steady` is how long playback has gone on since
// the stream began (none: not playing yet). Then a second deeper for every second played.
[[nodiscard]] constexpr std::uint32_t ramped_lead_ms(
    std::uint32_t target_ms, std::optional<std::chrono::milliseconds> steady) noexcept {
  if (target_ms <= kRampStartMs) {
    return target_ms;
  }
  if (!steady || *steady <= kRampAfter) {
    return kRampStartMs;
  }
  const std::int64_t grown =
      (*steady - std::chrono::duration_cast<std::chrono::milliseconds>(kRampAfter)).count();
  return static_cast<std::uint32_t>(
      std::min<std::int64_t>(target_ms, static_cast<std::int64_t>(kRampStartMs) + grown));
}

}  // namespace foc::start_rules
