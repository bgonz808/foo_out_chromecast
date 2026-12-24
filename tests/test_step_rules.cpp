#include "core/video/host/step_rules.h"

#include <algorithm>
#include <cstdint>
#include <limits>

#include "core/video/host/stepped_counter.h"
#include "testing.h"

namespace {

using foc::video::SteppedCounter;
using foc::video::step_rules::answers;
using foc::video::step_rules::index_among_all;
using foc::video::step_rules::let_go;
using foc::video::step_rules::Pause;
using foc::video::step_rules::pause;
using foc::video::step_rules::taken;
using foc::video::step_rules::time_let_pass_ms;
using foc::video::step_rules::timer_pause_ms;
using foc::video::step_rules::waits_for_its_clock;

// One thing that draws, as copy_graphics.cpp drives it: asked for pictures, let go, held.
struct Drawer {
  std::uint64_t asked = 0;
  std::uint64_t answered = 0;
  std::uint64_t let_go_for = 0;

  void ask() { ++asked; }
  // It finishes a picture: true if the picture is taken.
  bool present() {
    const bool take = taken(let_go_for, answered);
    if (take) {
      answered = let_go_for;
    }
    return take;
  }
  // After a present: true if it is let go to draw again (false: held).
  bool hold() {
    if (!let_go(asked, answered, let_go_for)) {
      return false;
    }
    let_go_for = asked;
    return true;
  }
};

FOC_TEST(step_rules_one_picture_for_each_ask) {
  Drawer drawer;
  // Drawing before anything was asked for: not taken, and then held.
  FOC_CHECK(!drawer.present());
  FOC_CHECK(!drawer.hold());
  for (int frame = 0; frame < 3; ++frame) {
    drawer.ask();
    FOC_CHECK(drawer.hold());      // let go for the ask
    FOC_CHECK(drawer.present());   // its picture is the answer
    FOC_CHECK(!drawer.hold());     // held until the next ask
    FOC_CHECK(!drawer.present());  // (were it to draw again all the same: not taken)
  }
}

// A picture that was being drawn when the ask came was drawn for the time before: the
// visualizer is let go again, and the picture it draws then is the one taken.
FOC_TEST(step_rules_a_picture_under_way_at_the_ask_is_not_the_answer) {
  Drawer drawer;
  drawer.ask();
  FOC_CHECK(!drawer.present());  // not let go for the ask yet
  FOC_CHECK(drawer.hold());
  FOC_CHECK(drawer.present());
}

// The Spectrum Analyzer, when frames after an unanswered one waited only 2 ms: it was
// let go for ask n, and by the time it presented asks n+1 and n+2 had been made. Taking
// only the latest ask's picture, it was never taken again.
FOC_TEST(step_rules_a_slow_draw_is_taken_though_asked_again_meanwhile) {
  Drawer drawer;
  drawer.ask();
  FOC_CHECK(drawer.hold());
  drawer.ask();
  drawer.ask();
  FOC_CHECK(drawer.present());  // drawn for ask 1: taken
  FOC_CHECK(drawer.hold());     // and let go at once for ask 3
  FOC_CHECK(drawer.present());
  FOC_CHECK(!drawer.hold());
}

// Let go for an ask, a visualizer that presents twice (or whose first present is not
// the one that counts) is not let go again for the same ask: it would spin.
FOC_TEST(step_rules_no_second_go_for_the_same_ask) {
  Drawer drawer;
  drawer.ask();
  FOC_CHECK(drawer.hold());
  FOC_CHECK(drawer.present());
  FOC_CHECK(!drawer.present());
  FOC_CHECK(!drawer.hold());
  // And one whose present never reaches us for that ask stays held, too.
  Drawer silent;
  silent.ask();
  FOC_CHECK(silent.hold());
  FOC_CHECK(!silent.hold());
}

FOC_TEST(step_rules_pauses_are_short_while_wanted_and_end_at_the_next_ask) {
  FOC_CHECK(pause(5, 4) == Pause::Short);
  FOC_CHECK(pause(7, 4) == Pause::Short);
  FOC_CHECK(pause(5, 5) == Pause::UntilNextAsk);
  FOC_CHECK(pause(0, 0) == Pause::UntilNextAsk);
}

FOC_TEST(step_rules_short_pauses_back_off) {
  using foc::video::step_rules::short_pause;
  constexpr std::int64_t kHalfMillisecond = 5000;  // in 100 ns
  FOC_CHECK(short_pause(0) == kHalfMillisecond);
  FOC_CHECK(short_pause(1) == 2 * kHalfMillisecond);
  FOC_CHECK(short_pause(2) == 4 * kHalfMillisecond);
  FOC_CHECK(short_pause(3) == 8 * kHalfMillisecond);
  FOC_CHECK(short_pause(4) == 8 * kHalfMillisecond);  // no longer than 4 ms
  FOC_CHECK(short_pause(1000) == 8 * kHalfMillisecond);
}

// Peak Meter ran a frame behind: a picture already there when the ask was made was
// taken for it. The Spectrogram painted on its own timer for the time before.
FOC_TEST(step_rules_the_answer_is_finished_after_the_ask_and_drawn_for_its_time) {
  constexpr double kFrame = 1.0 / 60.0;
  constexpr std::uint64_t kBefore = 10;
  const double time = 100 * kFrame;
  FOC_CHECK(!answers(kBefore, kBefore, true, time, time));               // it was waiting already
  FOC_CHECK(!answers(kBefore + 1, kBefore, true, time - kFrame, time));  // drawn for the frame before
  FOC_CHECK(answers(kBefore + 1, kBefore, true, time, time));
  FOC_CHECK(answers(kBefore + 2, kBefore, true, time + kFrame, time));  // (later still: never earlier)
  // A visualizer that never asks the time (a seekbar): any newer picture.
  FOC_CHECK(answers(kBefore + 1, kBefore, false, 0.0, time));
  FOC_CHECK(!answers(kBefore, kBefore, false, 0.0, time));
}

// A visualizer that keeps a frame schedule of its own on its counter - the Spectrum
// Analyzer 0.14's render loop (UIElementRendering.cpp, RenderThreadProc): it waits for the
// counter to reach its next frame (a millisecond less than that, then looks without waiting
// for the last 200 us), draws, and after its Present returns sets its next frame one
// "refresh rate limit" on - one frame ahead of now once more than 3 behind. Stepped, Present
// returns at the next ask (held), and a picture it draws after waiting answers an earlier
// let-go in copy_graphics' count: it is let go again at once.
struct ScheduledVisualizer {
  static constexpr std::int64_t kPerSecond = 10'000'000;
  static constexpr std::int64_t kLooksFor = 2'000;  // 200 us
  SteppedCounter counter;
  std::int64_t frame = 0;  // its own frame, in counts
  std::int64_t next = 0;
  bool told = false;  // asked the stream's time since the step (to draw)
  bool let_pass = true;
  std::uint64_t looks = 0;  // pauses of 0 (a spin, on a counter that stands)
  bool in_vain = false;     // its last pause waited in vain (the asker gives the ask up at once)

  void presented() {
    next += frame;
    if (counter.at(0) - next > 3 * frame) {
      next = counter.at(0) + frame;
    }
  }
  // True if it waits in vain (copy_graphics then gives the ask up, and holds it to the next).
  bool pause(std::uint32_t milliseconds) {
    in_vain = let_pass && waits_for_its_clock(counter.stepped(), told) &&
              counter.let_pass(std::int64_t{time_let_pass_ms(milliseconds)} * (kPerSecond / 1000));
    return in_vain;
  }
  // One go round its loop: true if it drew.
  bool go() {
    const std::int64_t left = next - counter.at(0);
    if (left > kLooksFor) {
      const std::int64_t milliseconds = left / (kPerSecond / 1000);  // (rounded down: the worst case)
      if (!pause(static_cast<std::uint32_t>(milliseconds > 1 ? milliseconds - 1 : 0)) && milliseconds <= 1) {
        ++looks;  // a wait of 0 that returned at once
      }
      return false;
    }
    if (left > 0) {
      if (!pause(0)) {
        ++looks;
      }
      return false;
    }
    told = true;
    return true;
  }
};

struct ScheduleRun {
  std::uint64_t answered = 0;  // asks with a picture drawn after their step
  std::uint64_t asks = 0;
  std::uint64_t given_up = 0;    // asks given up at once (it waited in vain)
  std::uint64_t timed_out = 0;   // asks that waited out the asker's patience
  std::uint64_t most_looks = 0;  // pauses of 0 for one ask (a spin shows here)
  bool ahead = false;            // its counter past the next frame's time at some point
};

enum class Outcome : std::uint8_t { Drew, GivenUp, TimedOut };

// One ask: the visualizer goes round its loop until it has drawn for it (held in its
// Present, or waiting after), waits in vain (given up at once), or the asker's patience runs
// out. `held`: in its Present (in: from the ask before; out: for the next).
Outcome one_ask(ScheduledVisualizer& drawer, std::int64_t frame, bool& held, bool& ahead) {
  constexpr std::uint64_t kGoesAtMost = 200;  // (the asker's patience, in goes)
  const std::int64_t stands = drawer.counter.at(0);
  if (held) {
    drawer.presented();  // its Present returns: let go by this ask
  }
  held = false;
  bool drew = false;
  for (std::uint64_t goes = 1; goes <= kGoesAtMost && !held; ++goes) {
    ahead = ahead || drawer.counter.at(0) > stands + frame;
    if (!drawer.go()) {
      if (drew) {
        return Outcome::Drew;  // drawn, and waiting: its pauses last until the next ask
      }
      if (drawer.in_vain) {
        return Outcome::GivenUp;  // the frame repeats at once; it pauses until the next ask
      }
      continue;
    }
    const bool after_waiting = !drew && goes > 1;
    drew = true;
    if (after_waiting) {
      drawer.presented();  // let go again at once: it may draw once more, for the same time
      continue;
    }
    held = true;
  }
  return drew ? Outcome::Drew : Outcome::TimedOut;
}

ScheduleRun run_scheduled(std::uint32_t frames_per_second, std::uint32_t limit_hz, bool let_pass) {
  constexpr std::uint64_t kAsks = 600;
  ScheduledVisualizer drawer;
  drawer.let_pass = let_pass;
  drawer.frame = ScheduledVisualizer::kPerSecond / limit_hz;
  const std::int64_t frame = ScheduledVisualizer::kPerSecond / frames_per_second;
  ScheduleRun run;
  bool held = false;
  for (std::uint64_t ask = 0; ask < kAsks; ++ask) {
    const double time = static_cast<double>(ask) / frames_per_second;
    drawer.counter.step(time, 0, ScheduledVisualizer::kPerSecond, frame);
    drawer.told = false;
    drawer.looks = 0;
    const Outcome outcome = one_ask(drawer, frame, held, run.ahead);
    run.most_looks = std::max(run.most_looks, drawer.looks);
    ++run.asks;
    run.answered += outcome == Outcome::Drew ? 1 : 0;
    run.given_up += outcome == Outcome::GivenUp ? 1 : 0;
    run.timed_out += outcome == Outcome::TimedOut ? 1 : 0;
  }
  return run;
}

// Every frame rate the picture offers, with the Spectrum Analyzer's limits: wherever its
// limit is at least the frame rate, every ask has its picture and none is given up; where it
// is lower, it draws what its limit lets it (no more can be had without running its motion
// fast) and every other ask is given up at once - none waits out the asker's patience. It
// never spins, and its counter never passes the next frame's time.
FOC_TEST(step_rules_a_visualizer_on_its_own_schedule_answers_every_ask) {
  for (const std::uint32_t fps : {24U, 25U, 30U, 50U, 60U}) {
    for (const std::uint32_t limit : {20U, 30U, 60U, 100U, 200U}) {
      const ScheduleRun run = run_scheduled(fps, limit, true);
      FOC_CHECK(!run.ahead);
      FOC_CHECK(run.most_looks <= 2);
      FOC_CHECK(run.timed_out == 0);
      if (limit >= fps) {
        FOC_CHECK(run.answered == run.asks);
        FOC_CHECK(run.given_up == 0);
      } else {
        FOC_CHECK(run.answered + 2 >= (run.asks * limit) / fps);
        FOC_CHECK(run.answered + run.given_up == run.asks);
      }
    }
  }
  // As it was: at 30 a second with its limit at 60 Hz, asks went without (every 4th).
  const ScheduleRun before = run_scheduled(30, 60, false);
  FOC_CHECK(before.answered < before.asks * 9 / 10);
  FOC_CHECK(run_scheduled(60, 60, false).answered == 600);  // 60 with 60 was right already
}

FOC_TEST(step_rules_a_timer_that_paces_a_visualizer_stands_for_its_pause) {
  FOC_CHECK(timer_pause_ms(-170'000, 17) == 17);  // MilkDrop 2 at 60: every 17 ms, first in 17
  FOC_CHECK(timer_pause_ms(0, 17) == 17);         // every 17 ms, the first at once
  FOC_CHECK(timer_pause_ms(-165'000, 0) == 17);   // once, in 16.5 ms: a whole 17
  FOC_CHECK(timer_pause_ms(-10'000, 0) == 1);
  FOC_CHECK(timer_pause_ms(-1, 0) == 1);
  FOC_CHECK(timer_pause_ms(-500'000, 0) == 50);
  FOC_CHECK(timer_pause_ms(-1'000'000, 0) == 100);  // (longer than a frame's: the caller's to judge)
  // Due at a time of day (2026, as Windows counts it), or at its start: not a pause.
  FOC_CHECK(timer_pause_ms(134'107'000'000'000'000, 0) == 0);
  FOC_CHECK(timer_pause_ms(0, 0) == 0);
  FOC_CHECK(timer_pause_ms(-170'000, -5) == 17);  // (a period below zero is none)
  FOC_CHECK(timer_pause_ms(std::numeric_limits<std::int64_t>::min(), 0) ==
            std::numeric_limits<std::uint32_t>::max());
}

FOC_TEST(step_rules_a_wait_made_without_its_timer_answers_as_with_it) {
  // MilkDrop 2 waits for {stop, timer, wake}; made as a pause, for {stop, wake}.
  FOC_CHECK(index_among_all(0, 1) == 0);  // the stop
  FOC_CHECK(index_among_all(1, 1) == 2);  // the wake
  // The timer first, or last.
  FOC_CHECK(index_among_all(0, 0) == 1);
  FOC_CHECK(index_among_all(1, 0) == 2);
  FOC_CHECK(index_among_all(0, 2) == 0);
  FOC_CHECK(index_among_all(1, 2) == 1);
}

}  // namespace
