// The tracks around the one playing, for layout C's band: those played before, in the order
// they played, and those to come - the playback queue, then the playing playlist's next items
// in its order (with Default or Repeat (playlist); a shuffled order is not known ahead). Kept on
// foobar2000's main thread, where the playlist and playback may be asked: when a track starts,
// and when the playing playlist or the order changes - never per frame. Copied from any thread.
//
// foobar2000 moves on to a track as it starts decoding it, ahead of what is heard by the
// output's buffer: the picture finds its own track in the list (it may be the one before the
// main thread's), and what lies either side of that is its history and its next.
#pragma once

#include <SDK/foobar2000.h>

#include "core/video/layout/band_grid.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace foc::layout {

// Enough tracks for every slot of a side, as albums of ten tracks.
inline constexpr std::size_t kMostPlayed = std::size_t{10} * video::layout::kMostSlots;
inline constexpr std::size_t kMostComing = std::size_t{10} * video::layout::kMostSlots;

struct Neighborhood {
  std::array<metadb_handle_ptr, kMostPlayed + 1 + kMostComing> tracks;  // in play order
  std::size_t count = 0;
  std::size_t playing = 0;    // foobar2000's track now (count: none)
  std::uint64_t version = 0;  // changes with every change
};

// The latest into `out` (its handles reassigned: nothing made) when its version is not `seen`.
// False: unchanged.
bool latest_neighborhood(std::uint64_t seen, Neighborhood& out);
[[nodiscard]] std::uint64_t neighborhood_version() noexcept;

}  // namespace foc::layout
