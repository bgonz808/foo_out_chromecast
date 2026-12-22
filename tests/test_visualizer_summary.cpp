// A visualizer's last cast as one line (core/video/stats/visualizer_summary.h): written and read
// back the same; a line that is not one gives none, one of 0.0.112's reads without asks; late seconds,
// "habitually late", its own pace and no answer.
#include <cstdint>
#include <optional>
#include <string>

#include "core/video/stats/visualizer_summary.h"
#include "testing.h"

namespace {

using foc::video::summary_from;
using foc::video::summary_text;
using foc::video::VisualizerSummary;

FOC_TEST(a_visualizer_summary_reads_back_as_written) {
  VisualizerSummary summary{.width = 3600,
                            .height = 1280,
                            .target_fps = 60,
                            .seconds = 120,
                            .late_seconds = 41,
                            .route = 7,
                            .refused = 1,
                            .drawn_vendor = 0x10DE,
                            .new_pictures = 4321,
                            .answers = {.asked = 7200, .declined = 3600, .unanswered = 12},
                            .draw = {900, 8100, 9800, 11000, 14200, 61000},
                            .encoder = {100, 1200, 3000, 4100, 145000, 230000},
                            .frame = {1500, 9500, 12000, 13000, 150000, 240000}};
  const std::string text = summary_text(summary);
  const std::optional<VisualizerSummary> back = summary_from(text);
  FOC_CHECK(back.has_value() && *back == summary);
  FOC_CHECK(!summary_from("").has_value());
  FOC_CHECK(!summary_from("2 3600 1280").has_value());                    // cut short
  FOC_CHECK(!summary_from("3" + text.substr(1)).has_value());             // a later version's
  FOC_CHECK(!summary_from(text.substr(0, text.size() / 2)).has_value());  // cut short
}

FOC_TEST(a_line_kept_by_0_0_112_reads_without_asks_or_reasons) {
  const std::optional<VisualizerSummary> old = summary_from(
      "1 1920 672 60 3173 2924 2 56421 679 16707 17273 17446 17749 101482 480 675 826 874 1031 14353 1633 "
      "18060 "
      "19149 19517 20127 103166");
  FOC_CHECK(old.has_value());
  FOC_CHECK(old && old->route == 2U && old->new_pictures == 56421U && old->refused == 0U);
  FOC_CHECK(old && old->answers == foc::video::Answers{} && !old->own_pace() && !old->no_answer());
  FOC_CHECK(old && old->frame.at(5) == 103166U);
}

FOC_TEST(its_own_pace_and_no_answer_by_their_shares_of_the_asks) {
  const VisualizerSummary half{.answers = {.asked = 1000, .declined = 500, .unanswered = 0}};
  FOC_CHECK(half.own_pace() && !half.no_answer() && half.declined_percent() == 50U);
  const VisualizerSummary silent{.answers = {.asked = 1000, .declined = 0, .unanswered = 50}};
  FOC_CHECK(!silent.own_pace() && silent.no_answer());
  const VisualizerSummary clean{.answers = {.asked = 7238, .declined = 0, .unanswered = 25}};  // the mock TV
  FOC_CHECK(!clean.own_pace() && !clean.no_answer());
  FOC_CHECK(VisualizerSummary{}.declined_percent() == 0U);  // nothing asked
}

FOC_TEST(late_seconds_and_habitually_late) {
  FOC_CHECK(VisualizerSummary::late_second(53, 60));   // under 54
  FOC_CHECK(!VisualizerSummary::late_second(54, 60));  // nine tenths: on time
  FOC_CHECK(!VisualizerSummary::late_second(27, 30));  // a forced 30: nine tenths of it
  VisualizerSummary summary{.seconds = 100, .late_seconds = 20};
  FOC_CHECK(summary.habitually_late());  // a fifth
  summary.late_seconds = 19;
  FOC_CHECK(!summary.habitually_late());
  summary = VisualizerSummary{.seconds = 20, .late_seconds = 20};
  FOC_CHECK(!summary.habitually_late());  // too short to say
  summary = VisualizerSummary{.seconds = 40, .new_pictures = 2000};
  FOC_CHECK(summary.achieved_fps() == 50.0);
}

}  // namespace
