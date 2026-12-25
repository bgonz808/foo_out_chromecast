// The rules of a stall (core/timing/stall_rules.h). Each was learned on a device; these keep
// them from being unlearned.
#include <chrono>
#include <cmath>
#include <optional>

#include "core/timing/stall_rules.h"
#include "testing.h"

namespace {

namespace rules = foc::stall_rules;
using Clock = rules::StuckWatch::Clock;
using std::chrono::milliseconds;
using std::chrono::seconds;

[[nodiscard]] bool at(double placed, double wanted) {
  constexpr double kClose = 1e-9;
  return std::fabs(placed - wanted) < kClose;
}

// This computer held still 9 s while the device played (2026-12-20): its last report said
// playing at 8.4 s, it had been sent to 13.7 s, and carried on in real time the report put
// it at 17.4 s. It stood at the end of what it had, and was placed there - and that end moved
// on with every send, so the picture due from it was given up all along (4.3 s of it).
FOC_TEST(a_device_run_past_what_it_was_sent_stands_at_its_last_report) {
  FOC_CHECK(at(rules::placed(8.4, 17.4, 13.7), 8.4));
  // Within what it was sent, the report carried on is its place, as ever.
  FOC_CHECK(at(rules::placed(8.4, 9.4, 13.7), 9.4));
  FOC_CHECK(at(rules::placed(13.7, 13.7, 13.7), 13.7));
  // A report past what was sent (a stream's first moments: sent counted a send behind) is
  // never more than what was sent.
  FOC_CHECK(at(rules::placed(14.0, 15.0, 13.7), 13.7));
}

// Held still 70 s (2026-12-20): sent 50 s more once this computer went on, the device went on
// buffering - for good.
FOC_TEST(a_device_buffering_on_after_it_was_sent_enough_is_stuck) {
  rules::StuckWatch watch;
  const Clock::time_point began{seconds(100)};
  constexpr std::uint64_t kStream = 1;
  constexpr std::uint64_t kAt = 13'700;  // sent when it was first seen stopped
  FOC_CHECK(!watch.look(began, true, kStream, kAt));
  // A second later it had been sent 50 s more: stuck 10 s after that, not before.
  const Clock::time_point sent = began + seconds(1);
  FOC_CHECK(!watch.look(sent, true, kStream, kAt + 50'000));
  FOC_CHECK(!watch.look(sent + rules::kStuckAfter - milliseconds(1), true, kStream, kAt + 50'000));
  FOC_CHECK(watch.look(sent + rules::kStuckAfter, true, kStream, kAt + 50'000));
  // Once: then not again for a while, whatever it says...
  FOC_CHECK(!watch.look(sent + rules::kStuckAfter + seconds(1), true, kStream, kAt + 60'000));
  FOC_CHECK(!watch.look(sent + rules::kStuckAfter + seconds(2), true, kStream, kAt + 70'000));
  // ...and again once that while is over, if it is still stuck.
  const Clock::time_point later = sent + rules::kStuckAfter + rules::kNextTryAfter;
  FOC_CHECK(!watch.look(later - milliseconds(1), true, kStream, kAt + 70'000));
  FOC_CHECK(watch.look(later, true, kStream, kAt + 70'000));
}

// Cut off (a mock TV that stopped reading, 2026-12-20): what the network's buffers took counts as
// sent, 3 s and more past the device's position, but nothing more is sent while it lasts - a
// device waiting for its sound, not stuck, however long.
FOC_TEST(a_device_cut_off_is_waiting_not_stuck) {
  rules::StuckWatch watch;
  const Clock::time_point began{seconds(100)};
  constexpr std::uint64_t kStream = 1;
  constexpr std::uint64_t kAt = 17'000;
  for (int second = 0; second <= 120; ++second) {
    FOC_CHECK(!watch.look(began + seconds(second), true, kStream, kAt + (rules::kSentEnoughMs - 1)));
  }
  // Its sound back, it goes on in under a second: never stuck, and the count begins anew.
  FOC_CHECK(!watch.look(began + seconds(121), true, kStream, kAt + 10'000));
  FOC_CHECK(!watch.look(began + seconds(122), false, kStream, kAt + 11'000));
  FOC_CHECK(!watch.look(began + seconds(123), true, kStream, kAt + 12'000));
  FOC_CHECK(!watch.look(began + seconds(124), true, kStream, kAt + 15'000));
  FOC_CHECK(
      !watch.look(began + seconds(124) + rules::kStuckAfter - milliseconds(1), true, kStream, kAt + 15'000));
}

// Another stream (a seek, a skip) is another stall: what was sent of the last one counts for
// nothing.
FOC_TEST(a_stall_is_of_one_stream) {
  rules::StuckWatch watch;
  const Clock::time_point began{seconds(100)};
  FOC_CHECK(!watch.look(began, true, 1, 13'000));
  FOC_CHECK(!watch.look(began + seconds(1), true, 1, 40'000));
  // The new stream, sent from 0: its own count.
  FOC_CHECK(!watch.look(began + seconds(2), true, 2, 1'000));
  FOC_CHECK(!watch.look(began + seconds(2) + rules::kStuckAfter, true, 2, 2'000));
  FOC_CHECK(!watch.look(began + seconds(3) + rules::kStuckAfter, true, 2, 1'000 + rules::kSentEnoughMs));
  FOC_CHECK(watch.look(began + seconds(3) + (rules::kStuckAfter * 2), true, 2, 1'000 + rules::kSentEnoughMs));
}

// A short stall comes and goes between two of the output's looks (a mock TV at 11 Mbit/s of a
// 2160p stream: 15 of at most 0.7 s, none told, 2026-12-25): counted as the device's word comes,
// told once over, with how long it lasted.
FOC_TEST(a_short_stall_between_two_looks_is_still_told) {
  const Clock::time_point began{seconds(100)};
  rules::Stalls stalls;
  // Playing at 20 s, then buffering: one begins.
  stalls = rules::noted(stalls, true, true, false, 20.0, began);
  FOC_CHECK(stalls.count == 1);
  FOC_CHECK(!rules::untold(stalls, 0));  // it lasts: not told yet (the output's own look may see it)
  // Playing again 600 ms later: over, and told as 600 ms at 20 s.
  stalls = rules::noted(stalls, false, false, true, 20.0, began + milliseconds(600));
  const std::optional<rules::Untold> told = rules::untold(stalls, 0);
  FOC_CHECK(told.has_value() && told->lasted == milliseconds(600) && at(told->position, 20.0) &&
            told->missed == 1);
  FOC_CHECK(!rules::untold(stalls, 1));  // once
  // Its later reports, playing on: nothing new.
  stalls = rules::noted(stalls, true, false, true, 21.0, began + seconds(2));
  FOC_CHECK(stalls.count == 1 && stalls.ended == began + milliseconds(600));
  // Two more before the output looks again: both counted, the last one's length told.
  stalls = rules::noted(stalls, true, true, false, 30.0, began + seconds(10));
  stalls = rules::noted(stalls, false, false, true, 30.0, began + seconds(10) + milliseconds(300));
  stalls = rules::noted(stalls, true, true, false, 31.0, began + seconds(11));
  stalls = rules::noted(stalls, false, true, false, 31.0,
                        began + seconds(11) + milliseconds(100));  // buffering still
  FOC_CHECK(!rules::untold(stalls, 1));
  stalls = rules::noted(stalls, false, false, true, 31.0, began + seconds(11) + milliseconds(400));
  const std::optional<rules::Untold> two = rules::untold(stalls, 1);
  FOC_CHECK(two.has_value() && two->missed == 2 && two->lasted == milliseconds(400) &&
            at(two->position, 31.0));
}

// A start's stop to buffer is the start's (watch_start), as the output's own look has it: not
// counted in the first second. Nor is buffering that did not follow playing (the start itself).
FOC_TEST(a_starts_buffering_is_not_a_stall) {
  const Clock::time_point began{seconds(100)};
  rules::Stalls stalls;
  stalls = rules::noted(stalls, false, true, false, 0.0, began);  // loading
  stalls = rules::noted(stalls, true, true, false, 0.4, began + seconds(1));
  stalls = rules::noted(stalls, true, true, false, rules::kStallsPastSeconds, began + seconds(2));
  FOC_CHECK(stalls.count == 0);
  stalls = rules::noted(stalls, false, false, true, 1.2, began + seconds(3));  // playing: nothing ended
  FOC_CHECK(stalls.count == 0 && stalls.ended == Clock::time_point{});
}

FOC_TEST(stall_rules_a_lost_stream_is_given_anew_twice_a_minute) {
  FOC_CHECK(rules::worth_a_new_stream(0, seconds{0}));
  FOC_CHECK(rules::worth_a_new_stream(rules::kMostNewStreams - 1, seconds{5}));
  FOC_CHECK(!rules::worth_a_new_stream(rules::kMostNewStreams, seconds{5}));
  FOC_CHECK(!rules::worth_a_new_stream(rules::kMostNewStreams, rules::kNextTryAfter - seconds{1}));
  FOC_CHECK(rules::worth_a_new_stream(rules::kMostNewStreams, rules::kNextTryAfter));
}

}  // namespace
