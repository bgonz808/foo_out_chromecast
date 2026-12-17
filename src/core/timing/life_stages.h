// What setting each part of the cast picture up and letting it go costs, and how long
// the gaps between streams are: the two figures that decide how long a part is worth
// keeping when nothing is being cast (a part that is back in a millisecond can go at
// once; one that takes a third of a second is kept for as long as a gap is likely to
// be).
//
// Counted for the life of the process, from whatever thread did the work; every
// figure is also an ETW event (trace.h: LifeStage, StreamGap), so a trace shows them
// beside the processor's and the graphics card's own.
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace foc::life_stages {

enum class Part : std::uint8_t {
  Encoder,         // its start; its end
  EncoderThread,   // the feed's thread started; stopped (what it still held given out)
  Converter,       // the card's conversion to NV12: made; let go
  Composer,        // the layout's: made; let go
  Host,            // the visualizer's host: the call that starts it; that stops it
  HostWindow,      // its window and element, on the copy's thread: opened; closed
  Ring,            // the shared textures: made; freed
  RingOpened,      // the reader's opening of one of them (set up only)
  RingFirstWrite,  // the first picture copied into one of them, on the processor (set up only)
  FirstPicture,    // from the host's start to the visualizer's first picture (set up only)
  FirstFrame,      // from the picture thread's start to the first frame out (set up only)
  All,             // the picture thread: until it takes work; from its last work to its end
};
inline constexpr std::size_t kParts = 12;
enum class Way : std::uint8_t { SetUp, LetGo };

[[nodiscard]] std::string_view name(Part part) noexcept;

// `part` took this long to set up (or to let go of).
void took(Part part, Way way, std::chrono::microseconds time) noexcept;

// Times its own life as `part`'s.
class Timed {
 public:
  Timed(Part part, Way way) noexcept : part_(part), way_(way), began_(std::chrono::steady_clock::now()) {}
  ~Timed() {
    took(part_, way_,
         std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - began_));
  }
  Timed(const Timed&) = delete;
  Timed& operator=(const Timed&) = delete;
  Timed(Timed&&) = delete;
  Timed& operator=(Timed&&) = delete;

 private:
  Part part_;
  Way way_;
  std::chrono::steady_clock::time_point began_;
};

// A stream's picture ended; the next one began: the time between is a gap (a stream
// following another at once is a gap of none).
void stream_ended() noexcept;
void stream_began() noexcept;

// Gaps are counted by length: up to each of these (ms), and longer than the last.
inline constexpr std::array<std::uint32_t, 7> kGapLimitsMs{100, 500, 1000, 2000, 5000, 15000, 60000};

struct Figures {
  std::uint32_t count = 0;
  std::uint32_t last_us = 0;
  std::uint32_t longest_us = 0;
};

struct Snapshot {
  std::array<std::array<Figures, 2>, kParts> parts{};  // [part][way]
  std::array<std::uint32_t, kGapLimitsMs.size() + 1> gaps{};
};
[[nodiscard]] Snapshot snapshot() noexcept;

// Forgets everything (tests).
void reset() noexcept;

}  // namespace foc::life_stages
