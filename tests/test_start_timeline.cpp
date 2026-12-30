// The start timeline (core/timing/start_timeline.h): each stage counts once after a
// LOAD, a new LOAD starts over, stalls count only once the device has played.
#include <cstddef>
#include <optional>

#include "core/timing/start_timeline.h"
#include "testing.h"

namespace {

namespace timeline = foc::start_timeline;

std::int32_t at(const timeline::Snapshot& snapshot, timeline::Stage stage) {
  return snapshot.ms.at(static_cast<std::size_t>(stage));
}

FOC_TEST(start_timeline_counts_each_stage_once_after_a_load) {
  timeline::loaded();
  timeline::reached(timeline::Stage::Request);
  timeline::reached(timeline::Stage::Header);
  const timeline::Snapshot first = timeline::snapshot();
  FOC_CHECK(first.started);
  FOC_CHECK(at(first, timeline::Stage::Request) >= 0 && at(first, timeline::Stage::Header) >= 0);
  FOC_CHECK(at(first, timeline::Stage::Playing) == -1);
  const std::int32_t request = at(first, timeline::Stage::Request);
  timeline::reached(timeline::Stage::Request);  // a second request (another connection)
  FOC_CHECK(at(timeline::snapshot(), timeline::Stage::Request) == request);
}

FOC_TEST(start_timeline_starts_over_on_a_new_load) {
  timeline::loaded();
  timeline::reached(timeline::Stage::Sound);
  timeline::loaded();
  FOC_CHECK(at(timeline::snapshot(), timeline::Stage::Sound) == -1);
}

FOC_TEST(start_timeline_counts_stalls_only_after_playing) {
  timeline::loaded();
  timeline::stalled();  // buffering before it ever played: the start, not a stall
  FOC_CHECK(timeline::snapshot().stalls == 0);
  timeline::reached(timeline::Stage::Playing);
  timeline::stalled();
  timeline::stalled();
  const timeline::Snapshot after = timeline::snapshot();
  FOC_CHECK(after.stalls == 2 && after.last_stall >= 0);
  timeline::loaded();
  FOC_CHECK(timeline::snapshot().stalls == 0);
}

FOC_TEST(start_timeline_keeps_where_the_device_first_said_it_plays) {
  timeline::loaded();
  FOC_CHECK(timeline::snapshot().playing_position_ms == -1);
  timeline::playing(0.242);
  FOC_CHECK(timeline::snapshot().playing_position_ms == 242);
  timeline::playing(5.0);  // said again: the first counts
  FOC_CHECK(timeline::snapshot().playing_position_ms == 242);
  timeline::loaded();
  FOC_CHECK(timeline::snapshot().playing_position_ms == -1);
  timeline::playing(std::nullopt);  // it said no position
  FOC_CHECK(timeline::snapshot().playing_position_ms == -1);
  FOC_CHECK(timeline::snapshot().ms.at(static_cast<std::size_t>(timeline::Stage::Playing)) >= 0);
}

FOC_TEST(start_timeline_counts_the_runs_loads_and_keeps_the_first) {
  timeline::loaded();
  const timeline::Snapshot one = timeline::snapshot();
  timeline::loaded();
  const timeline::Snapshot two = timeline::snapshot();
  FOC_CHECK(two.loads == one.loads + 1);
  FOC_CHECK(two.first_load_before_ms >= one.first_load_before_ms);
}

}  // namespace
