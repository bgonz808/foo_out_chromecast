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
// And by bytes (0.0.67): the device stalled by how many megabytes it held when it began
// to play, whatever seconds they were - the experiment's own starts as cases. Since 0.0.113
// they are bytes the device has acknowledged, and 2 MB of those begins cleanly.
FOC_TEST(a_start_with_a_picture_waits_for_megabytes_not_seconds) {
  constexpr std::uint64_t kWanted = 2000;
  // The stalls, as measured: 1.86 s in 1.75 MB (8 Mbit/s), 2.6 s in 1.68 MB (4 Mbit/s),
  // and the first one of all (sound far ahead of the picture). (One more, 2.23 s in 2.01 MB,
  // counted bytes handed to Windows, not yet on the device.)
  FOC_CHECK(!rules::enough_to_play({.sound_ms = 1860, .picture_ms = 1860, .bytes = 1'750'000}, kWanted));
  FOC_CHECK(!rules::enough_to_play({.sound_ms = 2600, .picture_ms = 2600, .bytes = 1'680'000}, kWanted));
  FOC_CHECK(!rules::enough_to_play({.sound_ms = 2600, .picture_ms = 1300, .bytes = 1'400'000}, kWanted));
  FOC_CHECK(!rules::enough_to_play({.sound_ms = 1500, .picture_ms = 1500, .bytes = 1'990'000}, kWanted));
  // The clean ones: 4 s in 4.08 MB; and 2160p60 HEVC, where 2 MB is about a second.
  FOC_CHECK(rules::enough_to_play({.sound_ms = 4000, .picture_ms = 4000, .bytes = 4'080'000}, kWanted));
  FOC_CHECK(rules::enough_to_play({.sound_ms = 1300, .picture_ms = 1300, .bytes = 2'000'000}, kWanted));
  // Megabytes of one of them alone are not a start: a second of both, at the least.
  FOC_CHECK(!rules::enough_to_play({.sound_ms = 5000, .picture_ms = 400, .bytes = 3'500'000}, kWanted));
  // Sound alone goes by its seconds, as ever (it starts in 0.64 s on a few kilobytes).
  FOC_CHECK(!rules::enough_to_play({.sound_ms = 1999, .picture_ms = std::nullopt, .bytes = 60'000}, kWanted));
  FOC_CHECK(rules::enough_to_play({.sound_ms = 2000, .picture_ms = std::nullopt, .bytes = 60'000}, kWanted));
  // Another amount asked for (a sweep).
  FOC_CHECK(
      rules::enough_to_play({.sound_ms = 1500, .picture_ms = 1500, .bytes = 2'500'000}, kWanted, 2'500'000));
}

// The freeze a second into every start (0.0.92): the device began holding 1.3 s of picture
// while a frame it would reach within 2 s was given up - so the picture must be made as far
// as that margin (and a quarter second) before "play", or as far as the sound written lets it.
FOC_TEST(a_start_with_a_picture_waits_for_the_picture_made_to_the_margin) {
  constexpr std::uint64_t kWanted = 2000;
  constexpr std::uint64_t kBytes = 3'200'000;
  const rules::Delivered delivered{.sound_ms = 2000, .picture_ms = 1300, .bytes = kBytes};
  // Enough delivered, the picture made to 1.3 s with 3 s of sound written: not yet.
  FOC_CHECK(!rules::enough_to_play(delivered, kWanted, kBytes,
                                   rules::Made{.picture_ms = 1300, .sound_written_ms = 3000}));
  // Made to the margin and its cushion: play; to the margin alone, not yet.
  FOC_CHECK(rules::enough_to_play(
      delivered, kWanted, kBytes,
      rules::Made{.picture_ms = rules::kPictureStartAheadMs, .sound_written_ms = 3000}));
  FOC_CHECK(
      !rules::enough_to_play(delivered, kWanted, kBytes,
                             rules::Made{.picture_ms = rules::kPictureMarginMs, .sound_written_ms = 3000}));
  // The sound written lets the picture go only to 1.5 s (its last half second the visualizer
  // reads ahead into): that far is enough.
  FOC_CHECK(rules::enough_to_play(delivered, kWanted, kBytes,
                                  rules::Made{.picture_ms = 1500, .sound_written_ms = 2000}));
  FOC_CHECK(!rules::enough_to_play(delivered, kWanted, kBytes,
                                   rules::Made{.picture_ms = 1400, .sound_written_ms = 2000}));
  // Made far enough is not enough alone: the bytes and the second delivered still count.
  FOC_CHECK(!rules::enough_to_play({.sound_ms = 2000, .picture_ms = 1300, .bytes = 1'000'000}, kWanted,
                                   kBytes, rules::Made{.picture_ms = 3000, .sound_written_ms = 4000}));
  // Not known: as before.
  FOC_CHECK(rules::enough_to_play(delivered, kWanted, kBytes));
}

// A device that wants more than the Chromecast Ultra before it plays: after a start that stalled,
// a megabyte more than that one had, up to 4 MB, for half an hour after its last such stall.
FOC_TEST(a_start_that_stalls_makes_the_next_ones_wait_for_more) {
  using Clock = rules::StartStepUp::Clock;
  constexpr std::uint64_t kBase = rules::kPictureStartBytes;
  const Clock::time_point t0{};
  rules::StartStepUp step;
  FOC_CHECK(step.wanted(kBase, t0) == kBase);  // as set, until one stalls
  // Told to play on 2.07 MB, it stalled: 3.07 MB from now.
  FOC_CHECK(step.stalled(kBase, 2'070'000, t0) == 3'070'000);
  FOC_CHECK(step.wanted(kBase, t0 + std::chrono::minutes(29)) == 3'070'000);
  // Again on that much: up to the most, and no further.
  FOC_CHECK(step.stalled(kBase, 3'100'000, t0 + std::chrono::minutes(1)) == rules::kMostStepUpBytes);
  FOC_CHECK(step.stalled(kBase, 4'200'000, t0 + std::chrono::minutes(2)) == rules::kMostStepUpBytes);
  // Kept for half an hour after the last stall, then as set again.
  FOC_CHECK(step.wanted(kBase, t0 + std::chrono::minutes(31)) == rules::kMostStepUpBytes);
  FOC_CHECK(step.wanted(kBase, t0 + std::chrono::minutes(32)) == kBase);
  // More set than the most it steps to: as set. None set (the bytes not gone by): none.
  rules::StartStepUp other;
  FOC_CHECK(other.stalled(5'000'000, 5'100'000, t0) == 5'000'000);
  FOC_CHECK(other.stalled(0, 1'000'000, t0) == 0);
}

// The buffer after a start, a seek or a skip: shallow, then deeper while playback is steady.
FOC_TEST(the_lead_begins_shallow_and_deepens_while_playback_is_steady) {
  constexpr std::uint32_t kTarget = 20000;
  FOC_CHECK(rules::ramped_lead_ms(kTarget, std::nullopt) == rules::kRampStartMs);  // not playing yet
  FOC_CHECK(rules::ramped_lead_ms(kTarget, milliseconds(0)) == rules::kRampStartMs);
  FOC_CHECK(rules::ramped_lead_ms(kTarget, seconds(8)) ==
            rules::kRampStartMs);  // steady, not yet long enough
  FOC_CHECK(rules::ramped_lead_ms(kTarget, seconds(10)) == rules::kRampStartMs + 2000);  // a second a second
  FOC_CHECK(rules::ramped_lead_ms(kTarget, seconds(22)) == 19000);
  FOC_CHECK(rules::ramped_lead_ms(kTarget, seconds(23)) == kTarget);
  FOC_CHECK(rules::ramped_lead_ms(kTarget, seconds(600)) == kTarget);  // and no further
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
