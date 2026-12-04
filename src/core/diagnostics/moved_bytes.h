// The bytes our code moves - every copy it makes of sound and pictures, stage by stage,
// counted as the bytes each copy writes (it reads about as many) where it is made: the work a cast does to
// memory, exact and attributed by construction (the user, 2026-12-04: "it's committed, not confirmed actual
// churn ... How to get actual, and attributed?"). An allocation is only room asked for (own_heap.h:
// requested) - often a free block used again, nothing touched - and a page fault only a
// first touch (4 KB zeroed by Windows); this is what is copied. Never added to those:
// they are different things. What the memory bus carries (the caches take much of it)
// needs the processor's counters and an administrator: not measured here.
//
// Any thread: a relaxed add per copy.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace foc::moved {

enum class Stage : std::uint8_t {
  SoundIn,       // the output's sound into the picture's pipeline (as float)
  SoundKept,     // into the hosted visualizer's sound window
  SoundRead,     // copied out of it for the visualizer (samples, and spectra's input)
  PictureCopy,   // a hosted visualizer's picture copied in memory
  CanvasUpload,  // a GDI visualizer's canvas sent to the card
  Convert,       // pictures converted in memory (to the encoder's format)
  FrameRing,     // encoded frames into their ring
  Fragment,      // frames and sound into the stream's fragments
  Sent,          // the stream sent to the device
};
inline constexpr std::size_t kStages = 9;

void add(Stage stage, std::size_t bytes) noexcept;

// Every stage's bytes since the DLL was loaded, in the order above.
[[nodiscard]] std::array<std::uint64_t, kStages> totals() noexcept;

[[nodiscard]] std::string_view name(Stage stage) noexcept;

}  // namespace foc::moved
