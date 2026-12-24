// A copy's own sense of time. A visualizer draws the sound of the moment its story
// tells it (vis_host.cpp), but it moves what it draws - falling peaks, a preset's
// motion - by counters of its own (QueryPerformanceCounter, GetTickCount, timeGetTime,
// the C++ library's steady clock), and many draw when a timer of their own says so
// (SetTimer). When frames are made on demand (stepped: one frame for each one asked
// for, faster or slower than real time), both follow the frame being made: the
// counters stand at its time, and the timers fire when it is wanted.
//
// Only the copy's own calls are answered here (its import table: see
// core/video/host/import_redirect.h); foobar2000, the original component and this
// component keep real time. The time of day is left alone.
#pragma once

#include <SDK/foobar2000.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>

#include "core/sync.h"
#include "core/video/host/stepped_counter.h"

namespace foc {

// The counters of one copy. While it has never been stepped they are Windows' own.
class CopyClock {
 public:
  // Stepped: the counters stand at the stream time `seconds` until stepped again. They
  // never go back: an earlier time (a new stream) leaves them where they are, and they
  // move on from there.
  // `frame`: seconds to the next frame (let_pass goes no further).
  void step(double seconds, double frame);
  // Stepped, and the copy not told the time since the step (it has not drawn for it):
  // so much of its time passes while it stands - never past the next frame's time
  // (step_rules::waits_for_its_clock). True if it waits for its clock in vain: it stands at
  // the next frame's time, and no more passes until the next step.
  bool let_pass(std::chrono::microseconds pause);
  // The copy asked the stream's time (to draw).
  void note_told() noexcept { told_.store(true, std::memory_order_relaxed); }
  // The counters run again, in real time, from where they stand.
  void run();

  // For the answers (any thread). Ticks are QueryPerformanceCounter's.
  [[nodiscard]] bool real() const noexcept { return counter_.real(); }
  // Stepped now: the copy's short pauses on thread pool timers are over at once.
  [[nodiscard]] bool stepping() const noexcept { return counter_.stepped(); }
  [[nodiscard]] std::int64_t ticks() const noexcept;
  [[nodiscard]] std::uint64_t milliseconds() const noexcept;        // as GetTickCount64 counts
  [[nodiscard]] std::uint32_t media_milliseconds() const noexcept;  // as timeGetTime counts

  // The copy's image in memory: whose calls these counters answer.
  void claim(std::uintptr_t begin, std::uintptr_t size) noexcept;
  [[nodiscard]] bool holds(std::uintptr_t address) const noexcept {
    return address - begin_.load(std::memory_order_relaxed) < size_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] bool claimed() const noexcept { return size_.load(std::memory_order_relaxed) != 0; }

 private:
  std::atomic<std::uintptr_t> begin_{0};
  std::atomic<std::uintptr_t> size_{0};
  video::SteppedCounter counter_;  // QueryPerformanceCounter, as the copy is told it
  std::atomic<bool> told_{false};  // the copy asked the stream's time since the last step
  // What the other counters read when the real one read zero (they count from elsewhere).
  std::int64_t milliseconds_at_zero_ = 0;
  std::uint32_t media_at_zero_ = 0;
};

// Copies are never unloaded: one clock for each, for as long as foobar2000 runs - this many.
inline constexpr std::size_t kCopyClocks = 32;

// Redirects the copy's clock and timer imports. Call right after loading the copy,
// before any of its code runs. The clock lives as long as foobar2000 does; null if it
// could not be had (the copy then keeps real time, and cannot be stepped exactly).
[[nodiscard]] CopyClock* watch_copy_time(HMODULE copy);

// The pause between frames a waitable timer stands for (step_rules::timer_pause_ms), in ms,
// if a copy set it for one (50 ms or less, with nothing to call back); 0 if none did. A wait
// for it is then such a pause (copy_graphics.cpp). Any thread: one sets it, another waits.
[[nodiscard]] std::uint32_t frame_timer_pause_ms(HANDLE timer) noexcept;

// Frames on demand: so much of the copy's time passes, for the copy whose code `caller`
// is in (an address in its image) - if it is stepped; never past its next frame's time.
// True if it waits for its clock in vain (CopyClock::let_pass).
[[nodiscard]] bool let_copy_time_pass(const void* caller, std::chrono::microseconds pause);
// The copy whose code `caller` is in asked the stream's time (CopyClock::note_told).
void note_copy_told_time(const void* caller) noexcept;

// On the thread that set them: the frame timers (SetTimer, 50 ms or less) of `root` and
// of the windows in it fire now, as if their time had come. Returns how many.
std::size_t fire_frame_timers(HWND root);

}  // namespace foc
