// The start timeline (core/timing/start_timeline.h): each stage counts once after a
// LOAD, a new LOAD starts over, stalls count only once the device has played.
#include <cstddef>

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

}  // namespace
