// How a visualizer answers the frames asked of it (core/video/host/answer_watch.h): its own pace and no
// answer told apart, each told once as it begins, again only after it has been gone a while.
#include <cstdint>
#include <optional>

#include "core/video/host/answer_watch.h"
#include "testing.h"

namespace {

using foc::video::Answers;
using foc::video::AnswerWatch;

// `count` seconds of the same asks; how many of them told, and the last told.
struct Run {
  std::uint32_t told = 0;
  std::optional<AnswerWatch::Told> last;
};
Run seconds(AnswerWatch& watch, std::uint32_t count, const Answers& each) {
  Run run;
  for (std::uint32_t second = 0; second < count; ++second) {
    if (const std::optional<AnswerWatch::Told> told = watch.second(each); told) {
      ++run.told;
      run.last = told;
    }
  }
  return run;
}

constexpr Answers kClean{.asked = 60, .declined = 0, .unanswered = 0};
constexpr Answers kHalfDeclined{.asked = 60, .declined = 30, .unanswered = 0};  // its own 30 under a 60 cast
constexpr Answers kSilent{.asked = 60, .declined = 0, .unanswered = 6};         // 10 %: no answer

FOC_TEST(a_clean_cast_tells_nothing) {
  AnswerWatch watch;
  // The mock TV's Spectrum Analyzer at 2160p60: 25 of 7238 asks without a picture.
  FOC_CHECK(seconds(watch, 120, Answers{.asked = 60, .declined = 0, .unanswered = 1}).told == 0U);
  FOC_CHECK(seconds(watch, 120, kClean).told == 0U);
}

FOC_TEST(its_own_pace_is_told_once_after_a_full_window) {
  AnswerWatch watch;
  FOC_CHECK(seconds(watch, AnswerWatch::kWindowSeconds - 1, kHalfDeclined).told ==
            0U);  // not on a few seconds
  const Run run = seconds(watch, 1, kHalfDeclined);
  FOC_CHECK(run.told == 1U);
  FOC_CHECK(run.last && run.last->trouble == AnswerWatch::Trouble::OwnPace);
  FOC_CHECK(run.last && run.last->over.asked == 600U && run.last->over.declined == 300U);
  FOC_CHECK(seconds(watch, 300, kHalfDeclined).told == 0U);  // while it lasts: told once
}

FOC_TEST(no_answer_is_told_apart_from_its_own_pace) {
  AnswerWatch watch;
  const Run run = seconds(watch, AnswerWatch::kWindowSeconds, kSilent);
  FOC_CHECK(run.told == 1U);
  FOC_CHECK(run.last && run.last->trouble == AnswerWatch::Trouble::NoAnswer);
  // Under the shares, neither: 19 % declined, 4 % unanswered.
  AnswerWatch under;
  FOC_CHECK(seconds(under, 60, Answers{.asked = 100, .declined = 19, .unanswered = 4}).told == 0U);
}

FOC_TEST(both_at_once_are_told_one_a_second) {
  AnswerWatch watch;
  const Answers both{.asked = 60, .declined = 30, .unanswered = 6};
  (void)seconds(watch, AnswerWatch::kWindowSeconds - 1, both);
  const std::optional<AnswerWatch::Told> first = watch.second(both);
  const std::optional<AnswerWatch::Told> second = watch.second(both);
  FOC_CHECK(first && first->trouble == AnswerWatch::Trouble::OwnPace);
  FOC_CHECK(second && second->trouble == AnswerWatch::Trouble::NoAnswer);
}

FOC_TEST(told_again_only_after_it_was_gone_a_while) {
  AnswerWatch watch;
  FOC_CHECK(seconds(watch, AnswerWatch::kWindowSeconds, kHalfDeclined).told == 1U);
  // A short calm (the window empties of it, then a few clean seconds): not told again.
  FOC_CHECK(seconds(watch, AnswerWatch::kWindowSeconds + 5, kClean).told == 0U);
  FOC_CHECK(seconds(watch, AnswerWatch::kWindowSeconds, kHalfDeclined).told == 0U);
  // Gone for the clear time: told again when it comes back.
  FOC_CHECK(seconds(watch, AnswerWatch::kWindowSeconds + AnswerWatch::kClearSeconds, kClean).told == 0U);
  FOC_CHECK(seconds(watch, AnswerWatch::kWindowSeconds, kHalfDeclined).told == 1U);
}

}  // namespace
