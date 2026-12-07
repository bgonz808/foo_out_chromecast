// When a frame is to be a keyframe, and why (core/video/encode/keyframe_policy.h): each
// rule on its own, and how they meet.
#include <cstdint>

#include "core/video/encode/keyframe_policy.h"
#include "testing.h"

namespace {

using foc::video::KeyframePolicy;
using foc::video::KeyframeReason;

constexpr std::uint64_t kEvery = 3600;     // 60 s at 60 a second
constexpr std::uint64_t kNotWithin = 120;  // 2 s

KeyframePolicy policy(bool at_cover = true) {
  return KeyframePolicy({.every = kEvery, .not_within = kNotWithin, .at_cover = at_cover});
}

// Frames `from` to `to` (not included) given, none asked for a keyframe from outside;
// how many came out keyframes, the last one's number.
struct Run {
  int keys = 0;
  std::uint64_t last = 0;
};
Run run(KeyframePolicy& keys, std::uint64_t from, std::uint64_t to) {
  Run seen;
  for (std::uint64_t frame = from; frame < to; ++frame) {
    if (keys.due(frame) != KeyframeReason::None) {
      (void)keys.given(frame);
      (void)keys.came_out(frame);
      ++seen.keys;
      seen.last = frame;
    } else {
      (void)keys.given(frame);
    }
  }
  return seen;
}

FOC_TEST(keyframe_policy_starts_a_stream_on_one_and_keeps_the_schedule) {
  KeyframePolicy keys = policy();
  keys.stream_started();
  FOC_CHECK(keys.due(0) == KeyframeReason::Start && keys.wanted());
  FOC_CHECK(keys.given(0) == KeyframeReason::Start && !keys.wanted());
  FOC_CHECK(keys.came_out(0) == KeyframeReason::Start);
  // Then one every `every` frames: 3600, 7200, 10800 - not one before.
  FOC_CHECK(keys.due(kEvery - 1) == KeyframeReason::None);
  const Run seen = run(keys, 1, (3 * kEvery) + 1);
  FOC_CHECK(seen.keys == 3 && seen.last == 3 * kEvery);
}

FOC_TEST(keyframe_policy_gives_a_connection_one_at_once_and_counts_from_it) {
  KeyframePolicy keys = policy();
  keys.stream_started();
  (void)run(keys, 0, 1000);
  keys.connection_asked();
  FOC_CHECK(keys.due(1000) == KeyframeReason::Resume);
  FOC_CHECK(keys.given(1000) == KeyframeReason::Resume && keys.came_out(1000) == KeyframeReason::Resume);
  // The schedule from there: the next at 1000 + every, not at every.
  FOC_CHECK(keys.due(kEvery) == KeyframeReason::None);
  (void)keys.given(kEvery);
  FOC_CHECK(keys.due(1000 + kEvery) == KeyframeReason::Interval);
  // Always, even just after another keyframe.
  (void)keys.given(1000 + kEvery);
  keys.connection_asked();
  FOC_CHECK(keys.due(1001 + kEvery) == KeyframeReason::Resume);
}

FOC_TEST(keyframe_policy_keys_a_new_cover_not_just_after_another_and_only_when_asked_to) {
  KeyframePolicy keys = policy();
  keys.stream_started();
  (void)keys.given(0);
  (void)keys.came_out(0);
  // A stream's first cover, a moment after its first keyframe: none.
  keys.cover_changed(12);
  FOC_CHECK(keys.due(12) == KeyframeReason::None);
  (void)run(keys, 12, 2000);
  // A new cover later: one, and the schedule counted from it.
  keys.cover_changed(2000);
  FOC_CHECK(keys.due(2000) == KeyframeReason::PictureChange);
  FOC_CHECK(keys.given(2000) == KeyframeReason::PictureChange);
  FOC_CHECK(keys.came_out(2000) == KeyframeReason::PictureChange);
  FOC_CHECK(keys.due(kEvery) == KeyframeReason::None && keys.due(2000 + kEvery) == KeyframeReason::Interval);
  // Switched off: a cover is no reason.
  KeyframePolicy off = policy(false);
  off.stream_started();
  (void)off.given(0);
  off.cover_changed(2000);
  FOC_CHECK(off.due(2000) == KeyframeReason::None);
}

FOC_TEST(keyframe_policy_keeps_the_first_reason_and_counts_from_the_encoder_s_own) {
  KeyframePolicy keys = policy();
  keys.stream_started();
  (void)keys.given(0);
  (void)keys.came_out(0);
  (void)run(keys, 1, 3000);
  // A connection asks, then a cover changes before the frame: the connection's reason.
  keys.connection_asked();
  keys.cover_changed(3000);
  FOC_CHECK(keys.due(3000) == KeyframeReason::Resume && keys.given(3000) == KeyframeReason::Resume);
  // The encoder makes one of its own: told as its own, and the schedule counts from it.
  FOC_CHECK(keys.came_out(3000) == KeyframeReason::Resume);
  (void)run(keys, 3001, 5000);
  FOC_CHECK(keys.came_out(5000) == KeyframeReason::Encoder && keys.last_key() == 5000);
  FOC_CHECK(keys.due(3000 + kEvery) == KeyframeReason::None);
  FOC_CHECK(keys.due(5000 + kEvery) == KeyframeReason::Interval);
  // A frame that came out a keyframe but was given as none, late: still the encoder's.
  (void)keys.given(5000 + kEvery);
  FOC_CHECK(keys.came_out(5001 + kEvery) == KeyframeReason::Encoder);
}

FOC_TEST(keyframe_policy_with_no_schedule_keys_only_what_is_asked) {
  KeyframePolicy keys({.every = 0, .not_within = kNotWithin, .at_cover = true});
  keys.stream_started();
  (void)keys.given(0);
  const Run seen = run(keys, 1, 100000);
  FOC_CHECK(seen.keys == 0);
  keys.connection_asked();
  FOC_CHECK(keys.due(100000) == KeyframeReason::Resume);
}

}  // namespace
