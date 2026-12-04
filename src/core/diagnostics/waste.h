// What a cast throws away at a drop - a skip, a seek, a stop: the sound and the picture
// made for the device that it had not played yet. The device is fed up to the lead ahead
// (20 s by default), so each drop can throw away that much: reckoned here, so that the
// price of a deep lead can be measured over real listening (the output adds each drop up;
// stream_log.h keeps them for reading afterwards).
#pragma once

#include <cstdint>

namespace foc::waste {

// The picture made for a stream and not played: the frames before `made` (one past the
// newest made) from the device's position `played` on (frames of the stream's sound at
// `sample_rate`; 0 - not started, or a stream waiting behind the playing one - all of
// them), in seconds of the stream.
[[nodiscard]] double picture_unplayed_seconds(std::uint64_t made, std::uint64_t played,
                                              std::uint32_t sample_rate,
                                              std::uint32_t frames_per_second) noexcept;

// Added up since foobar2000 started.
struct Totals {
  std::uint64_t drops = 0;
  double sound_seconds = 0.0;
  double picture_seconds = 0.0;
  std::uint64_t played_seconds = 0;  // seconds the device played meanwhile
};

}  // namespace foc::waste
