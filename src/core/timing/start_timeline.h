// How long a cast takes to start: from the LOAD sent to the device, through the
// device asking for the stream and the first sound and picture sent, to the device
// saying it plays. One timeline: the latest LOAD's (a queued stream the device asks
// for ahead of time is not a start, and does not begin one).
//
// A stream with both sound and picture plays only once the device has both at the
// playing position, so whichever comes later decides when the sound starts.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace foc::start_timeline {

// Picture: the first fragment with a picture sent; Drawn: the first frame showing what
// the visualizer drew (before it, the picture is the encoder's blank first frame).
enum class Stage : std::uint8_t { Request, Header, Sound, Picture, Drawn, Playing };
inline constexpr std::size_t kStages = 6;

// A LOAD was sent: a new timeline begins.
void loaded() noexcept;

// `stage` was reached; only the first time after a LOAD counts.
void reached(Stage stage) noexcept;

struct Snapshot {
  bool started = false;  // a LOAD has been sent
  // Milliseconds after the LOAD for each stage; -1 if not reached (yet).
  std::array<std::int32_t, kStages> ms{-1, -1, -1, -1, -1, -1};
  std::uint32_t stalls = 0;      // times the device stopped to wait for data after it played
  std::int32_t last_stall = -1;  // ms after the LOAD
};

// The device was playing and now waits for data.
void stalled() noexcept;
[[nodiscard]] Snapshot snapshot() noexcept;

// Called (on whatever thread saw it) when a start is complete - the device plays - and
// after each stall.
using Listener = void (*)(const Snapshot& start);
void set_listener(Listener listener) noexcept;

}  // namespace foc::start_timeline
