// Whether a track starts where foobar2000 names the track the next samples belong to (the
// output's hint_source). A different track does. The same track does only as a repeat -
// repeat track, a one-track playlist - and a repeat can only come once its whole length has
// been written, while a stream runs (playback is gapless). The same track named anywhere else
// is foobar2000 saying it again: before the first samples after a seek (no stream runs yet),
// or partway through. (The user, 2026-12-07: "the track time will actually keep counting
// instead of resetting at the song restart" - a repeat was taken for a second naming.)
#pragma once

#include <cstdint>

namespace foc::track_starts {

struct Naming {
  bool same_track = false;              // the track already playing named again
  bool streaming = false;               // a stream is running (samples written since it opened)
  std::uint64_t frames_into_track = 0;  // sample frames written since the track began (from a seek's place)
  double length_seconds = 0.0;          // the track's length; 0: unknown (a stream)
  std::uint32_t sample_rate = 0;
};

// A decoded length differs a little from the tagged one: this much short of it still counts.
inline constexpr double kSlackSeconds = 1.0;
inline constexpr double kSlackShare = 0.01;

[[nodiscard]] constexpr bool starts(const Naming& naming) noexcept {
  if (!naming.same_track) {
    return true;
  }
  if (!naming.streaming || naming.length_seconds <= 0.0 || naming.sample_rate == 0) {
    return false;
  }
  const double whole = naming.length_seconds - kSlackSeconds - (naming.length_seconds * kSlackShare);
  return static_cast<double>(naming.frames_into_track) >= whole * static_cast<double>(naming.sample_rate);
}

}  // namespace foc::track_starts
