// The picture's pace at a start (core/video/stream/picture_pace.h).
#include <chrono>
#include <cstdint>

#include "core/video/stream/picture_pace.h"
#include "testing.h"

namespace {

using foc::video::learn_cost;
using foc::video::start_stride;
using std::chrono::microseconds;
using std::chrono::milliseconds;

constexpr std::uint32_t kMost = 3;
constexpr std::uint64_t kTarget = 135;  // 2.25 s at 60 a second

// The case that froze (2026-12-05): 2160p60 HEVC Better, ~80 pictures a second (12.5 ms each):
// 135 frames in about a second take one frame in two - the picture moves at 30 a second for its
// first two seconds instead of standing still a second in.
FOC_TEST(a_slow_encoder_starts_one_frame_in_two) {
  FOC_CHECK(start_stride(0, kTarget, 12'500, milliseconds(1050), kMost) == 2);
  // On the way, as the picture gets there, every frame again.
  FOC_CHECK(start_stride(100, kTarget, 12'500, milliseconds(500), kMost) == 1);
  FOC_CHECK(start_stride(kTarget, kTarget, 12'500, milliseconds(500), kMost) == 1);
}

// Faster (~160 a second) and smaller pictures get there with every frame: nothing changes.
FOC_TEST(a_quick_encoder_starts_with_every_frame) {
  FOC_CHECK(start_stride(0, kTarget, 6'250, milliseconds(1050), kMost) == 1);
  FOC_CHECK(start_stride(0, kTarget, 3'000, milliseconds(1050), kMost) == 1);
}

// Not measured yet (the stream's first picture): every frame.
FOC_TEST(an_unknown_pace_starts_with_every_frame) {
  FOC_CHECK(start_stride(0, kTarget, 0, milliseconds(1050), kMost) == 1);
}

// Very slow, or the time gone: at most `most` (20 a second at 60), never 0.
FOC_TEST(the_start_stride_has_bounds) {
  FOC_CHECK(start_stride(0, kTarget, 50'000, milliseconds(1050), kMost) == kMost);
  FOC_CHECK(start_stride(10, kTarget, 12'500, microseconds(0), kMost) == kMost);
  FOC_CHECK(start_stride(10, kTarget, 12'500, microseconds(-5), kMost) == kMost);
  FOC_CHECK(start_stride(10, kTarget, 12'500, microseconds(0), 0) == 1);
}

// The pace learned: the first picture taken as it is, a slower one believed sooner than a faster.
FOC_TEST(the_pace_is_learned_slower_first) {
  FOC_CHECK(learn_cost(0, 12'000) == 12'000);
  FOC_CHECK(learn_cost(10'000, 18'000) == 12'000);      // two eighths of the way up
  FOC_CHECK(learn_cost(10'000, 2'000) == 9'000);        // one eighth of the way down
  FOC_CHECK(learn_cost(10'000, 5'000'000) == 257'500);  // a stalled picture counts as a second at most
  std::uint32_t cost = 0;
  for (int i = 0; i < 40; ++i) {
    cost = learn_cost(cost, 12'500);
  }
  FOC_CHECK(cost == 12'500);
}

}  // namespace
