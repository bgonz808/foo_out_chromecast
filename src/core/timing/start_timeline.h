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
#include <optional>
#include <string>
#include <vector>

namespace foc::start_timeline {

// Picture: the first fragment with a picture sent; Drawn: the first frame showing what
// the visualizer drew (before it, the picture is the encoder's blank first frame).
enum class Stage : std::uint8_t { Request, Header, Sound, Picture, Drawn, Playing };
inline constexpr std::size_t kStages = 6;

// A LOAD was sent: a new timeline begins.
void loaded() noexcept;
// The same for a stream queued behind what the device still plays (after a restart of
// foobar2000): the timeline begins as it is queued, and its "playing" is the device moving on to it.
void queued() noexcept;

// `stage` was reached; only the first time after a LOAD counts.
void reached(Stage stage) noexcept;

// The device said it plays (Stage::Playing), at `position_seconds` into the stream (none:
// it did not say). Said a little after it began: the position tells how long before.
void playing(std::optional<double> position_seconds) noexcept;

struct Snapshot {
  bool started = false;  // a LOAD has been sent
  bool queued = false;   // ... no: the stream was queued behind what the device played (queued())
  // Milliseconds after the LOAD for each stage; -1 if not reached (yet).
  std::array<std::int32_t, kStages> ms{-1, -1, -1, -1, -1, -1};
  std::uint32_t stalls = 0;      // times the device stopped to wait for data after it played
  std::int32_t last_stall = -1;  // ms after the LOAD
  std::int32_t resumed = -1;     // ms after the LOAD at which it played again after that stall; -1: not yet
  // Where in the stream the device was when it first said it plays, ms; -1: not said.
  std::int32_t playing_position_ms = -1;
  // LOADs sent in this run of the plugin, and how long before this one the first of them
  // was, ms (0: this is the first). The first is what stopped whatever the device played.
  std::uint32_t loads = 0;
  std::int32_t first_load_before_ms = 0;
};

// The device was playing and now waits for data.
void stalled() noexcept;

// What happened on the way, for the first seconds after a LOAD (kNoteSeconds; at most
// kNotes of them): each fragment sent, each thing the device said. Kept with the time
// after the LOAD; told with a stall, so that a stall right after a start explains
// itself. Cheap; nothing is formatted once the notes are full or the time is over.
inline constexpr int kNoteSeconds = 6;
inline constexpr std::size_t kNotes = 240;
[[nodiscard]] bool noting() noexcept;
void note(std::string text) noexcept;
struct Note {
  std::int32_t ms = 0;
  std::string text;
};
[[nodiscard]] std::vector<Note> notes() noexcept;
[[nodiscard]] Snapshot snapshot() noexcept;

// Called (on whatever thread saw it) when a start is complete - the device plays - and
// after each stall.
using Listener = void (*)(const Snapshot& start);
void set_listener(Listener listener) noexcept;

}  // namespace foc::start_timeline
