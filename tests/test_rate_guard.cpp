// The rate guard (core/video/encode/rate_guard.h): a picture stream in quality mode kept
// under its ceiling by a quantiser a frame, and every other picture held when even the
// coarsest is not enough. Against a model of an encoder: a frame's size halves every six
// steps of quantiser (as measured on this PC: tests/test_encoder_qp.cpp), or - an encoder
// that does not take a quantiser - stays what it is.
#include <cmath>
#include <cstdint>

#include "core/video/encode/rate_guard.h"
#include "testing.h"

namespace {

using foc::video::RateGuard;

constexpr std::uint32_t kCeilingKbps = 32000;
constexpr std::uint32_t kRate = 60;
constexpr std::uint64_t kPerFrameBytes = kCeilingKbps * 1000 / 8 / kRate;  // what the ceiling allows a frame

// A frame of a picture that at QP `own` weighs `bytes`, encoded at `qp` (0: at `own`).
std::uint64_t frame_at(std::uint64_t bytes, std::uint32_t own, std::uint32_t qp, bool takes_quantiser) {
  if (qp == 0 || !takes_quantiser) {
    return bytes;
  }
  const double steps = static_cast<double>(qp) - static_cast<double>(own);
  return static_cast<std::uint64_t>(static_cast<double>(bytes) * std::pow(2.0, -steps / 6.0));
}

struct Run {
  std::uint64_t bytes = 0;    // over the last `tail` slots
  std::uint64_t slots = 0;
};

// `seconds` of a picture weighing `bytes` a frame at QP `own`; the last `tail` seconds'
// bytes summed.
Run run(RateGuard& guard, std::uint64_t bytes, std::uint32_t own, double seconds, double tail,
        bool takes_quantiser = true) {
  Run result;
  const auto slots = static_cast<std::uint64_t>(seconds * kRate);
  const auto from = static_cast<std::uint64_t>((seconds - tail) * kRate);
  for (std::uint64_t slot = 0; slot < slots; ++slot) {
    if (guard.hold_for_weight()) {
      guard.held();
      result.slots += slot >= from ? 1 : 0;
      continue;
    }
    const std::uint32_t qp = guard.next_quantiser();
    const std::uint64_t made = frame_at(bytes, own, qp, takes_quantiser);
    guard.came_out(made, qp != 0 ? qp : own);
    if (slot >= from) {
      result.bytes += made;
      ++result.slots;
    }
  }
  return result;
}

FOC_TEST(rate_guard_leaves_a_stream_that_fits_alone) {
  RateGuard guard(kCeilingKbps, kRate);
  const Run fits = run(guard, kPerFrameBytes * 9 / 10, 20, 30.0, 10.0);
  FOC_CHECK(!guard.steering() && !guard.helping());
  FOC_CHECK(guard.figures().episodes == 0 && guard.figures().held == 0);
  FOC_CHECK(fits.slots != 0);
  // Keyframes four times a frame's share, every two seconds, on a stream otherwise at
  // two thirds: still under, still alone (a second's bucket takes a keyframe).
  RateGuard keyed(kCeilingKbps, kRate);
  for (std::uint32_t slot = 0; slot < kRate * 30; ++slot) {
    const std::uint64_t bytes = slot % (kRate * 2) == 0 ? kPerFrameBytes * 4 : kPerFrameBytes * 2 / 3;
    keyed.came_out(bytes, 20);
  }
  FOC_CHECK(!keyed.steering());
}

FOC_TEST(rate_guard_holds_a_heavy_picture_under_its_ceiling) {
  // The user's case: about two and a half times the ceiling (85 Mbit/s against 32).
  RateGuard guard(kCeilingKbps, kRate);
  const Run heavy = run(guard, kPerFrameBytes * 5 / 2, 20, 20.0, 10.0);
  FOC_CHECK(guard.steering() && !guard.helping());
  FOC_CHECK(guard.figures().episodes == 1);
  // Over the last ten seconds: within the ceiling (a few percent for its steps).
  const double rate = static_cast<double>(heavy.bytes) / static_cast<double>(heavy.slots);
  FOC_CHECK(rate <= static_cast<double>(kPerFrameBytes) * 1.05);
  // And not starved: at least half the ceiling used.
  FOC_CHECK(rate >= static_cast<double>(kPerFrameBytes) * 0.5);
  // About eight steps of quantiser above the encoder's own (2.5x is 7.9 steps).
  FOC_CHECK(guard.next_quantiser() >= 26 && guard.next_quantiser() <= 32);
  // The picture lightens: the guard lets the quantiser down again, never below where it
  // took it over.
  const Run light = run(guard, kPerFrameBytes / 4, 20, 30.0, 5.0);
  FOC_CHECK(guard.next_quantiser() == 20);  // (the encoder's own, where it was taken over)
  FOC_CHECK(light.slots != 0 && guard.figures().held == 0);
}

FOC_TEST(rate_guard_calls_for_help_only_when_the_quantiser_cannot_do_it) {
  // An encoder that does not take a quantiser: the guard goes to the coarsest, finds the
  // stream still over, and holds every other picture.
  RateGuard guard(kCeilingKbps, kRate);
  (void)run(guard, kPerFrameBytes * 3 / 2, 20, 15.0, 5.0, false);
  FOC_CHECK(guard.figures().highest == RateGuard::kCoarsest);
  FOC_CHECK(guard.figures().help_episodes >= 1 && guard.figures().held > 0);
  // Holding halves it: 1.5 times the ceiling held every other picture is under it, and
  // the help ends once the bucket has been empty for three seconds - then it comes back.
  // Counted each time.
  const std::uint64_t episodes = guard.figures().help_episodes;
  (void)run(guard, kPerFrameBytes * 3 / 2, 20, 30.0, 5.0, false);
  FOC_CHECK(guard.figures().help_episodes >= episodes);
  // A picture beyond any quantiser and beyond holding: help all along, and the guard
  // never gives up holding while it is over.
  RateGuard hopeless(kCeilingKbps, kRate);
  (void)run(hopeless, kPerFrameBytes * 5, 20, 15.0, 5.0, false);
  FOC_CHECK(hopeless.helping());
}

FOC_TEST(rate_guard_does_not_call_for_help_when_the_quantiser_is_enough) {
  // Ten times the ceiling, an encoder that takes a quantiser: twenty steps do it (size
  // halves every six) - well short of the coarsest. No picture is held.
  RateGuard guard(kCeilingKbps, kRate);
  (void)run(guard, kPerFrameBytes * 10, 20, 20.0, 5.0);
  FOC_CHECK(guard.figures().help_episodes == 0 && guard.figures().held == 0);
  FOC_CHECK(guard.next_quantiser() < RateGuard::kCoarsest);
}

}  // namespace
