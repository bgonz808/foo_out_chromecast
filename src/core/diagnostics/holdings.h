// What of ours exists right now, part by part, in which state and why - and every change
// of that, with its time: the story of a cast's set-up, its keeping and its letting go
// as it happened (the ledger beside this counts objects; life_stages.h times the work).
//
// Each part says its own state where it changes (set); the page (Preferences >
// Chromecast > Debug > Resources) shows the rows, the changes and lanes over time; every
// change is an ETW event (trace.h: Holding) and goes to a listener (the events' list).
// Nothing here runs by itself: no thread, no timer.
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/text/fixed_text.h"

namespace foc::holdings {

enum class Part : std::uint8_t {
  Server,      // the HTTP server the device fetches streams from
  Session,     // the control connection to the device, and the receiver on it
  Picture,     // the picture's pipeline: its thread and what it owns
  Encoder,     // the video encoder (inside the pipeline)
  Visualizer,  // the hosted visualizer, its window, the layout and the shared textures
  CardDevice,  // the graphics card's device captured pictures are drawn and kept on
  Covers,      // the last tracks' covers, read once
};
inline constexpr std::size_t kParts = 7;

enum class State : std::uint8_t {
  None,       // does not exist
  SettingUp,  // being made
  InUse,      // working for a stream
  Kept,       // exists with nothing to do, for a reason (and until a time, if it has one)
  LettingGo,  // being taken down
};

using Clock = std::chrono::steady_clock;

[[nodiscard]] std::string_view name(Part part) noexcept;
[[nodiscard]] std::string_view name(State state) noexcept;

// `part` is in `state` from now on, because of `why`; kept `until` then, if that is
// known. The same state again changes only its reason and its time (no change is told).
// (Neither can fail: a record that cannot be written is left out. For destructors too.)
void set(Part part, State state, std::string_view why = {},
         std::optional<Clock::time_point> until = std::nullopt) noexcept;
// Something that happened to `part` in the state it is in ("LOAD sent").
void note(Part part, std::string_view what) noexcept;

struct Row {
  State state = State::None;
  Clock::time_point since;                 // in that state since
  std::string why;
  std::optional<Clock::time_point> until;  // kept until then
};

struct Change {
  Clock::time_point at;
  Part part = Part::Server;
  State from = State::None;
  State to = State::None;  // == from: a note
  std::string why;
  std::chrono::milliseconds after{0};  // how long it had been in `from`
};

// The last so many changes are remembered.
inline constexpr std::size_t kChanges = 240;

struct Snapshot {
  std::array<Row, kParts> rows;
  std::vector<Change> changes;  // oldest first
};
[[nodiscard]] Snapshot snapshot();
// A count that changes whenever the record does (a state, a reason, a note): a reader
// that keeps a snapshot takes another only when this has moved - the record is 240
// changes with their words, not to be copied whole for nothing.
[[nodiscard]] std::uint64_t version();

// "Encoder: setting up -> in use after 218 ms (started)"; a note: "Session: LOAD sent
// (ready for 12 ms)".
[[nodiscard]] Line text(const Change& change);

// Told of every change, on the thread that made it, outside any lock of this.
using Listener = void (*)(const Change& change);
void set_listener(Listener listener) noexcept;

// Forgets everything (tests).
void reset();

}  // namespace foc::holdings
