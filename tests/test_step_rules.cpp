#include "core/video/host/step_rules.h"

#include <cstdint>

#include "testing.h"

namespace {

using foc::video::step_rules::answers;
using foc::video::step_rules::let_go;
using foc::video::step_rules::Pause;
using foc::video::step_rules::pause;
using foc::video::step_rules::taken;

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

}  // namespace
