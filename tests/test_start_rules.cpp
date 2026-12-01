// The rules of a start and of the buffer after it (core/timing/start_rules.h). Each was
// learned on a device; these keep them from being unlearned.
#include <chrono>
#include <cstdint>
#include <optional>

#include "core/timing/start_rules.h"
#include "testing.h"

namespace {

namespace rules = foc::start_rules;
using std::chrono::milliseconds;
using std::chrono::seconds;

// The stall right after a start (0.0.65): two seconds of sound were enough for "play"
// while the picture stood at 1.3 s. With a picture, it counts as much as the sound.
FOC_TEST(a_start_waits_for_the_picture_as_much_as_for_the_sound) {
  constexpr std::uint64_t kWanted = 2000;
  FOC_CHECK(!rules::enough_to_play({.sound_ms = 2600, .picture_ms = 1300}, kWanted));  // the stall, as measured
  FOC_CHECK(!rules::enough_to_play({.sound_ms = 1900, .picture_ms = 2400}, kWanted));
  FOC_CHECK(rules::enough_to_play({.sound_ms = 3600, .picture_ms = 2000}, kWanted));
  // Sound alone: its two seconds, as ever.
  FOC_CHECK(!rules::enough_to_play({.sound_ms = 1999, .picture_ms = std::nullopt}, kWanted));
  FOC_CHECK(rules::enough_to_play({.sound_ms = 2000, .picture_ms = std::nullopt}, kWanted));
  // A shorter wait asked for (the sweep): both still count.
  FOC_CHECK(rules::enough_to_play({.sound_ms = 1000, .picture_ms = 1000}, 1000));
  FOC_CHECK(!rules::enough_to_play({.sound_ms = 1000, .picture_ms = 999}, 1000));
}

// The buffer after a start, a seek or a skip: shallow, then deeper while playback is steady.
FOC_TEST(the_lead_begins_shallow_and_deepens_while_playback_is_steady) {
  constexpr std::uint32_t kTarget = 20000;
  FOC_CHECK(rules::ramped_lead_ms(kTarget, std::nullopt) == rules::kRampStartMs);      // not playing yet
  FOC_CHECK(rules::ramped_lead_ms(kTarget, milliseconds(0)) == rules::kRampStartMs);
  FOC_CHECK(rules::ramped_lead_ms(kTarget, seconds(8)) == rules::kRampStartMs);        // steady, not yet long enough
  FOC_CHECK(rules::ramped_lead_ms(kTarget, seconds(10)) == rules::kRampStartMs + 2000);  // a second a second
  FOC_CHECK(rules::ramped_lead_ms(kTarget, seconds(22)) == 19000);
  FOC_CHECK(rules::ramped_lead_ms(kTarget, seconds(23)) == kTarget);
  FOC_CHECK(rules::ramped_lead_ms(kTarget, seconds(600)) == kTarget);                  // and no further
  // It never passes the target on the way, whatever the target.
  for (std::uint32_t target = 0; target <= 60000; target += 2500) {
    std::uint32_t before = 0;
    for (int steady = 0; steady <= 80; ++steady) {
      const std::uint32_t lead = rules::ramped_lead_ms(target, seconds(steady));
      FOC_CHECK(lead <= target && lead >= before);
      before = lead;
    }
  }
  // A target at or under the start (sound scaled by the slider keeps its lead short): as it is.
  FOC_CHECK(rules::ramped_lead_ms(3000, std::nullopt) == 3000);
  FOC_CHECK(rules::ramped_lead_ms(0, seconds(100)) == 0);
}

}  // namespace
