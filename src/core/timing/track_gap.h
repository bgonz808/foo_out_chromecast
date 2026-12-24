// What a picture shows between two tracks of a skip. foobar2000 stops the track playing ("starting
// another"), starts the next, and names it once it is open: meanwhile it says it plays but names no
// track (in the sandbox 66-245 ms for tracks on a network share, 4-6 ms from a local disk). Shown then
// was "Nothing is playing" and an empty band, built again from nothing once the track was named. The
// user, 2026-12-23: "maybe there needs to be a brief holdover from the exiting track ... if the Next
// track's metadata is already known, show it rather than the Exiting track holdover?"
//
// So: the track a Next goes to, if it is known ahead (the playback queue, then the playing playlist in
// its order); else the track before the skip - until a track is named, playback stops, or the hold
// ends.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace foc::track_gap {

// The longest a track is shown for one not yet named: then "Nothing is playing" again.
inline constexpr std::chrono::seconds kHoldAtMost{5};

enum class Shown : std::uint8_t {
  Named,    // the track foobar2000 names
  Next,     // the one a Next goes to, known ahead
  Before,   // the one playing before the skip
  Nothing,  // stopped, or no track named for longer than the hold
};

struct Moment {
  bool playing = false;  // foobar2000 says it plays
  bool named = false;    // and names a track
  // Since a stop to start another track, with no track named since (none: not skipping).
  std::optional<std::chrono::steady_clock::duration> skipping_for = std::nullopt;
  bool next_known = false;    // where a Next of this skip goes
  bool before_known = false;  // the track before it
};

[[nodiscard]] constexpr Shown shown(const Moment& moment) noexcept {
  if (moment.named) {
    return Shown::Named;
  }
  if (!moment.playing || !moment.skipping_for.has_value() || *moment.skipping_for >= kHoldAtMost) {
    return Shown::Nothing;
  }
  if (moment.next_known) {
    return Shown::Next;
  }
  return moment.before_known ? Shown::Before : Shown::Nothing;
}

// Where a Next goes among the tracks around the one playing (in play order, `playing` its place): the
// one after `from` - the track playing, or where an earlier Next of the same skip went. None: not known
// (a shuffled order, the end of the playlist, `from` not among them).
template <typename Track>
[[nodiscard]] constexpr std::optional<std::size_t> next_after(std::span<const Track> order,
                                                              std::size_t playing, const Track& from) {
  for (std::size_t at = playing; at + 1 < order.size(); ++at) {
    if (order[at] == from) {
      return at + 1;
    }
  }
  return std::nullopt;
}

}  // namespace foc::track_gap
