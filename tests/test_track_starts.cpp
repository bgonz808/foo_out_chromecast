// Whether a track starts where foobar2000 names it (core/timing/track_starts.h): a different
// track always; the same one only as a repeat - its whole length written, a stream running.
#include <cstdint>

#include "core/timing/track_starts.h"
#include "testing.h"

namespace {

using foc::track_starts::Naming;
using foc::track_starts::starts;

constexpr std::uint32_t kRate = 44100;
constexpr double kLength = 300.0;

constexpr std::uint64_t frames(double seconds) {
  return static_cast<std::uint64_t>(seconds * kRate);
}

FOC_TEST(a_different_track_always_starts) {
  FOC_CHECK(starts(Naming{.same_track = false}));
  FOC_CHECK(starts(Naming{.same_track = false,
                          .streaming = true,
                          .frames_into_track = frames(10),
                          .length_seconds = kLength,
                          .sample_rate = kRate}));
}

FOC_TEST(the_same_track_named_again_partway_is_not_a_start) {
  FOC_CHECK(!starts(Naming{.same_track = true,
                           .streaming = true,
                           .frames_into_track = frames(60),
                           .length_seconds = kLength,
                           .sample_rate = kRate}));
}

FOC_TEST(a_repeat_starts_once_its_whole_length_is_written) {
  // At its end (a decoded length a little short of the tagged one still counts) ...
  FOC_CHECK(starts(Naming{.same_track = true,
                          .streaming = true,
                          .frames_into_track = frames(297.5),
                          .length_seconds = kLength,
                          .sample_rate = kRate}));
  // ... and not before the slack (a second and 1 %: 296 s of 300).
  FOC_CHECK(!starts(Naming{.same_track = true,
                           .streaming = true,
                           .frames_into_track = frames(295),
                           .length_seconds = kLength,
                           .sample_rate = kRate}));
}

FOC_TEST(after_a_seek_near_the_end_the_same_track_is_not_a_start) {
  // Named before the new stream's first samples: no stream runs, wherever the seek went.
  FOC_CHECK(!starts(Naming{.same_track = true,
                           .streaming = false,
                           .frames_into_track = frames(299),
                           .length_seconds = kLength,
                           .sample_rate = kRate}));
}

FOC_TEST(a_track_of_unknown_length_never_repeats) {
  FOC_CHECK(!starts(Naming{.same_track = true,
                           .streaming = true,
                           .frames_into_track = frames(10000),
                           .length_seconds = 0.0,
                           .sample_rate = kRate}));
}

}  // namespace
