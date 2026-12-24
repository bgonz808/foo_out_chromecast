// Frames on demand: the rules by which a hosted visualizer's pictures are asked for,
// taken and held (the mechanics - events, threads, hooks - are the component's:
// copy_graphics.cpp). Pictures are asked for by number: `asked` is the latest ask,
// `answered` the ask the last picture taken was drawn for, and each thing that draws (a
// swap chain, a Direct2D target, a canvas, an OpenGL context) remembers the ask it was
// last let go to draw for (`let_go_for`; 0: never).
//
// Each rule here is the fix of a failure that was measured (docs/picture-paths.md,
// "Frames on demand"); the tests name them.
#pragma once

#include <cstdint>
#include <limits>
#include <utility>

namespace foc::video::step_rules {

// A finished picture is taken if what drew it was let go for an ask that has no
// picture yet - whether or not it has been asked for again meanwhile (whoever asks may
// have gone on without it: taking only the picture of the very latest ask left a slow
// visualizer never taken at all). One finished without having been let go (drawn before
// the clocks were set), or a second one for the same ask, is not.
[[nodiscard]] constexpr bool taken(std::uint64_t let_go_for, std::uint64_t answered) noexcept {
  return let_go_for > answered;
}

// After finishing a picture, what drew it is held until there is an ask without a
// picture that it has not yet drawn for (it is then let go for `asked`). Held, it
// draws nothing nobody takes; let go for an ask it has drawn for already, it would spin.
[[nodiscard]] constexpr bool let_go(std::uint64_t asked, std::uint64_t answered,
                                    std::uint64_t let_go_for) noexcept {
  return asked != answered && asked != let_go_for;
}

// A pause between frames (a wait or sleep of at most a frame or so) on a thread that
// draws, or sets another to draw.
enum class Pause : std::uint8_t {
  Short,         // a picture is wanted: half a millisecond at most
  UntilNextAsk,  // none is: as long as asked for, but over when a picture is next asked for
};
// Never over at once, however often: a thread that goes round without drawing must not
// spin, and a few goes "at once" are used up just while the thread it waits for is busy.
[[nodiscard]] constexpr Pause pause(std::uint64_t asked, std::uint64_t answered) noexcept {
  return asked != answered ? Pause::Short : Pause::UntilNextAsk;
}

// How long the nth short pause in a row for one ask lasts (n from 0), in units of 100 ns:
// half a millisecond, then twice as long each time, up to 4 ms. The first comes soon
// enough for a thread that only had to wait for another to get free; one that goes
// round and round without a picture coming wakes ever less often (measured: a pacing
// thread woke 1067 times a second at a fixed half millisecond).
[[nodiscard]] constexpr std::int64_t short_pause(std::uint32_t nth) noexcept {
  constexpr std::uint64_t kHalfMillisecond = 5000;
  constexpr std::uint32_t kLongest = 3;  // 4 ms
  return static_cast<std::int64_t>(kHalfMillisecond << (nth < kLongest ? nth : kLongest));
}

// A visualizer that keeps a frame schedule of its own on its counter (the Spectrum
// Analyzer: next frame = last + 1 / its refresh rate limit, and one frame ahead of "now" once
// more than 3 behind) waits for that counter to reach its next frame. Stepped, the counter
// stands until the next ask - and the next ask waits for this one's picture: at 30 frames a
// second with its limit at 60 Hz, every 4th ask waited out the asker's patience (22 new
// pictures a second, 2026-12-20). So while a picture is wanted and nothing has been drawn
// since the step, a pause of a thread that draws lets its time pass (up to the next frame's
// time: SteppedCounter::let_pass) - one millisecond more than the pause, as such a
// visualizer waits a millisecond less than its frame is due, and a pause of 0 (a wait
// that only looks) one: never a spin on a counter that stands. "Drawn" is "told the time":
// a visualizer asks the stream's time to draw, and a picture under way at the ask (drawn
// for the time before) does not count.
[[nodiscard]] constexpr bool waits_for_its_clock(bool stepped, bool told_since_step) noexcept {
  return stepped && !told_since_step;
}
[[nodiscard]] constexpr std::uint32_t time_let_pass_ms(std::uint32_t pause_ms) noexcept {
  return pause_ms + 1;
}

// A visualizer may pace itself with a waitable timer of its own (MilkDrop 2: one due every
// 1000 / its frame rate limit ms - 33, 30 a second, as it comes - waited for together with a
// stop and a wake for as long as it takes; so it drew 30 pictures a second however fast they
// were asked for, and a 60p cast showed each twice and was never made ahead: 2026-12-23).
// Stepped, a wait for such a timer is a pause between frames: the one it was set for, in
// milliseconds - its period, or for a timer due once its due time from now (`due`: in 100 ns,
// negative from now, as Windows takes it). 0: none (due at a time of day: not a pause).
[[nodiscard]] constexpr std::uint32_t timer_pause_ms(std::int64_t due, std::int32_t period_ms) noexcept {
  constexpr std::int64_t kPerMillisecond = 10'000;
  if (period_ms > 0) {
    return static_cast<std::uint32_t>(period_ms);
  }
  if (due >= 0) {
    return 0;
  }
  const std::int64_t from_now =
      due == std::numeric_limits<std::int64_t>::min() ? std::numeric_limits<std::int64_t>::max() : -due;
  const std::int64_t ms = (from_now / kPerMillisecond) + (from_now % kPerMillisecond != 0 ? 1 : 0);
  return std::cmp_greater(ms, std::numeric_limits<std::uint32_t>::max())
             ? std::numeric_limits<std::uint32_t>::max()
             : static_cast<std::uint32_t>(ms);
}

// A wait for several things one of which is such a timer is made without it, as the pause
// it stands for (copy_graphics.cpp). The visualizer is told which of all it waited for came:
// the `index`th of the others is this one of all, the timer at `timer` left out.
[[nodiscard]] constexpr std::uint32_t index_among_all(std::uint32_t index, std::uint32_t timer) noexcept {
  return index < timer ? index : index + 1;
}

// Whoever asked takes as the answer a picture finished after the ask (`number` is
// counted up with every picture; `before` was the newest at the ask) and drawn for the
// time asked for or later (`drawn_at`; `knows_time` false: the visualizer never asked
// the time, and any newer picture is the answer). A picture that was already waiting,
// or one drawn for an earlier time, is not: taking it left the pictures a frame behind.
[[nodiscard]] constexpr bool answers(std::uint64_t number, std::uint64_t before, bool knows_time,
                                     double drawn_at, double time) noexcept {
  constexpr double kSameTime = 1e-6;
  return number > before && (!knows_time || drawn_at >= time - kSameTime);
}

}  // namespace foc::video::step_rules
