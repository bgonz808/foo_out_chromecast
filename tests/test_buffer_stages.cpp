// Where a stream stands between what the device plays and what the plugin has taken
// (core/timing/buffer_stages.h): three stages, each the stretch between two points, none below zero.
#include <cstdint>
#include <optional>

#include "core/timing/buffer_stages.h"
#include "testing.h"

namespace {

using foc::buffer_stages::Points;
using foc::buffer_stages::reach;
using foc::buffer_stages::Stages;
using foc::buffer_stages::stages_of;

constexpr std::uint64_t kSecond = 48'000;  // frames

FOC_TEST(buffer_stages_cut_the_line_at_its_points) {
  const Stages stages = stages_of(Points{
      .played = 10 * kSecond, .delivered = 12 * kSecond, .sent = 13 * kSecond, .written = 14 * kSecond});
  FOC_CHECK(stages.on_device == 2 * kSecond);
  FOC_CHECK(stages.in_flight == kSecond);
  FOC_CHECK(stages.waiting == kSecond);
}

FOC_TEST(buffer_stages_a_position_carried_past_what_was_acknowledged_leaves_none_on_the_device) {
  // (The device's position carried forward from its report, the acknowledgments read 250 ms apart.)
  const Stages stages = stages_of(Points{
      .played = 12 * kSecond, .delivered = 11 * kSecond, .sent = 13 * kSecond, .written = 13 * kSecond});
  FOC_CHECK(stages.on_device == std::uint64_t{0});
  FOC_CHECK(stages.in_flight == 2 * kSecond);
  FOC_CHECK(stages.waiting == std::uint64_t{0});
}

FOC_TEST(buffer_stages_no_stage_is_counted_twice_when_counters_cross) {
  // Acknowledged past sent, sent past written (read a moment apart): each no further than the next point out.
  const Stages stages =
      stages_of(Points{.played = 0, .delivered = 5 * kSecond, .sent = 4 * kSecond, .written = 3 * kSecond});
  FOC_CHECK(stages.on_device == 3 * kSecond);
  FOC_CHECK(stages.in_flight == std::uint64_t{0});
  FOC_CHECK(stages.waiting == std::uint64_t{0});
}

FOC_TEST(buffer_stages_with_a_picture_the_device_plays_no_further_than_its_picture) {
  // 3 s of sound, the picture to 2 s: 2 s.
  FOC_CHECK(reach({.sound = 3 * kSecond, .with_picture = true, .picture = 2 * kSecond}) == 2 * kSecond);
  // The picture further than the sound: the sound.
  FOC_CHECK(reach({.sound = kSecond, .with_picture = true, .picture = 5 * kSecond}) == kSecond);
  // Before the picture's first keyframe: nowhere, whatever the sound.
  FOC_CHECK(reach({.sound = 3 * kSecond, .with_picture = true, .picture = std::nullopt}) == std::uint64_t{0});
  // Sound alone: the sound.
  FOC_CHECK(reach({.sound = kSecond, .with_picture = false, .picture = std::nullopt}) == kSecond);
}

}  // namespace
