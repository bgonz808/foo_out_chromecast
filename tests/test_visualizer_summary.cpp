// A visualizer's last cast as one line (core/video/stats/visualizer_summary.h): written and read
// back the same; a line that is not one gives none; late seconds and "habitually late".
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
                            .new_pictures = 4321,
                            .draw = {900, 8100, 9800, 11000, 14200, 61000},
                            .encoder = {100, 1200, 3000, 4100, 145000, 230000},
                            .frame = {1500, 9500, 12000, 13000, 150000, 240000}};
  const std::string text = summary_text(summary);
  const std::optional<VisualizerSummary> back = summary_from(text);
  FOC_CHECK(back.has_value() && *back == summary);
  FOC_CHECK(!summary_from("").has_value());
  FOC_CHECK(!summary_from("2 3600 1280").has_value());                    // another version's
  FOC_CHECK(!summary_from(text.substr(0, text.size() / 2)).has_value());  // cut short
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
