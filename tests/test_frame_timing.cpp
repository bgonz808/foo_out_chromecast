#include <cmath>
#include <cstdint>

#include "core/video/stream/frame_timing.h"
#include "testing.h"

using foc::video::FrameTiming;

namespace {

constexpr std::uint32_t kCd = 44100;
constexpr std::uint32_t kHiRes = 192000;

bool near(double value, double expected) {
  return std::abs(value - expected) < 1e-12;
}

// Every rate a picture may have, against the sound's rates: a frame's place in time and
// the frames a stretch of sound covers agree with each other, exactly.
FOC_TEST(frame_timing_agrees_with_the_sound) {
  for (const std::uint32_t rate : {24U, 25U, 30U, 50U, 60U}) {
    const FrameTiming timing(rate);
    FOC_CHECK(timing.frames_per_second() == rate);
    FOC_CHECK(timing.frames_in(2) == 2ULL * rate);
    for (const std::uint32_t sample_rate : {kCd, 48000U, 96000U, kHiRes}) {
      // A second of sound covers a second of frames, and the next frame begins there.
      FOC_CHECK(timing.frames_over_by(sample_rate, sample_rate) == rate);
      FOC_CHECK(timing.first_frame_at(sample_rate, sample_rate) == rate);
      for (std::uint64_t samples = 0; samples < 3ULL * sample_rate; samples += 997) {
        const std::uint64_t over = timing.frames_over_by(samples, sample_rate);
        const std::uint64_t first = timing.first_frame_at(samples, sample_rate);
        const bool on_a_frame = (samples * rate) % sample_rate == 0;
        FOC_CHECK(first == (on_a_frame ? over : over + 1));
        // The frames over end at or before the sound; the next one does not.
        FOC_CHECK(timing.seconds_of(over) * sample_rate <= static_cast<double>(samples) + 1e-6);
        FOC_CHECK(timing.seconds_of(over + 1) * sample_rate > static_cast<double>(samples) - 1e-6);
      }
    }
  }
}

FOC_TEST(frame_timing_places_a_frame) {
  const FrameTiming timing(60);
  FOC_CHECK(timing.frame_duration().count() == 16666);
  FOC_CHECK(near(timing.seconds_of(90), 1.5));
  FOC_CHECK(timing.milliseconds_of(90) == 1500);
  FOC_CHECK(near(timing.middle_of(0), 0.5 / 60.0));
  FOC_CHECK(timing.frames_over_by(1.5) == 90);
  FOC_CHECK(timing.frames_over_by(-1.0) == 0);      // before the stream starts
  FOC_CHECK(timing.frames_over_by(735, kCd) == 1);  // 735 samples: exactly a frame at 60
  FOC_CHECK(timing.first_frame_at(735, kCd) == 1);
  FOC_CHECK(timing.first_frame_at(736, kCd) == 2);
  FOC_CHECK(timing.frames_over_by(1000, 0) == 0);  // no sound rate yet: no frames
  const FrameTiming none(0);                       // a rate of 0 counts as 1
  FOC_CHECK(none.frames_per_second() == 1);
  FOC_CHECK(near(FrameTiming(24).frame_seconds(), 1.0 / 24.0));
}

}  // namespace
