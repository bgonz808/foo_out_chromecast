// The stages of setting up and letting go (core/timing/life_stages.h): each part's
// count, last and longest time, by way; and the gaps between streams by length.
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <thread>

#include "core/timing/life_stages.h"
#include "testing.h"

namespace {

namespace stages = foc::life_stages;
using std::chrono::microseconds;
using std::chrono::milliseconds;

FOC_TEST(life_stages_keep_count_last_and_longest_by_part_and_way) {
  stages::reset();
  stages::took(stages::Part::Encoder, stages::Way::SetUp, microseconds(300'000));
  stages::took(stages::Part::Encoder, stages::Way::SetUp, microseconds(280'000));
  stages::took(stages::Part::Encoder, stages::Way::LetGo, microseconds(9'000));
  stages::took(stages::Part::Ring, stages::Way::SetUp, microseconds(-5));  // (never negative)
  const stages::Snapshot now = stages::snapshot();
  const stages::Figures& start = now.parts.at(static_cast<std::size_t>(stages::Part::Encoder)).at(0);
  FOC_CHECK(start.count == 2);
  FOC_CHECK(start.last_us == 280'000);
  FOC_CHECK(start.longest_us == 300'000);
  const stages::Figures& end = now.parts.at(static_cast<std::size_t>(stages::Part::Encoder)).at(1);
  FOC_CHECK(end.count == 1);
  FOC_CHECK(end.longest_us == 9'000);
  const stages::Figures& ring = now.parts.at(static_cast<std::size_t>(stages::Part::Ring)).at(0);
  FOC_CHECK(ring.count == 1);
  FOC_CHECK(ring.last_us == 0);
  FOC_CHECK(now.parts.at(static_cast<std::size_t>(stages::Part::Host)).at(0).count == 0);
  FOC_CHECK(!stages::name(stages::Part::All).empty());
  stages::reset();
}

FOC_TEST(life_stages_time_a_scope) {
  stages::reset();
  {
    const stages::Timed timed(stages::Part::Composer, stages::Way::SetUp);
    std::this_thread::sleep_for(milliseconds(3));
  }
  const stages::Figures made =
      stages::snapshot().parts.at(static_cast<std::size_t>(stages::Part::Composer)).at(0);
  FOC_CHECK(made.count == 1);
  FOC_CHECK(made.last_us >= 2'000);
  stages::reset();
}

FOC_TEST(life_stages_count_gaps_between_streams_by_length) {
  stages::reset();
  stages::stream_began();  // (no stream ended before it: not a gap)
  stages::stream_ended();
  stages::stream_began();  // at once: the shortest
  stages::stream_began();  // (counted once)
  stages::stream_ended();
  std::this_thread::sleep_for(milliseconds(130));
  stages::stream_began();  // 100-500 ms
  const stages::Snapshot now = stages::snapshot();
  FOC_CHECK(now.gaps.at(0) == 1);
  FOC_CHECK(now.gaps.at(1) == 1);
  std::size_t all = 0;
  for (const std::uint32_t count : now.gaps) {
    all += count;
  }
  FOC_CHECK(all == 2);
  stages::reset();
}

}  // namespace
