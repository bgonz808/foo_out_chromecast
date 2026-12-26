// Sound shedding at a fixed depth (core/sound/bit_shed.h): a shed block keeps whole steps of the
// kept depth, within the dither's reach of the sound, with no bias and the error of TPDF dither
// (half a step, root mean square); a block that has no more bits than that is left as it is.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

#include "core/sound/bit_shed.h"
#include "testing.h"

namespace {

using foc::sound::BitShed;

constexpr unsigned kTwentyFour = 24;
constexpr std::size_t kFrames = 4096;

// Two channels of tones at 24 bits, with a little noise of each one's own.
std::vector<std::vector<std::int32_t>> music(double level) {
  std::vector<std::vector<std::int32_t>> channels(2, std::vector<std::int32_t>(kFrames));
  std::uint32_t noise = 777;
  for (std::size_t frame = 0; frame < kFrames; ++frame) {
    constexpr double kTurn = 2.0 * std::numbers::pi;
    const double time = static_cast<double>(frame) / 48000.0;
    for (std::size_t channel = 0; channel < 2; ++channel) {
      noise = (noise * 1664525U) + 1013904223U;
      const double tone = level * std::sin(kTurn * (220.0 + (110.0 * static_cast<double>(channel))) * time);
      channels.at(channel).at(frame) =
          static_cast<std::int32_t>(std::lround(tone)) + (static_cast<std::int32_t>(noise >> 20U) - 2048);
    }
  }
  return channels;
}

FOC_TEST(a_shed_block_keeps_whole_steps_near_the_sound_without_bias) {
  constexpr unsigned kKeep = 12;
  constexpr auto kStep = static_cast<std::int32_t>(std::uint32_t{1} << (kTwentyFour - kKeep));
  const std::vector<std::vector<std::int32_t>> was = music(4'000'000.0);
  std::vector<std::vector<std::int32_t>> shed = was;
  BitShed bits(kTwentyFour, kKeep);
  FOC_CHECK(bits.on() && bits.keep() == kKeep);
  bits.apply(shed, kFrames);
  double sum = 0.0;
  double squares = 0.0;
  bool whole = true;
  bool near = true;
  for (std::size_t channel = 0; channel < 2; ++channel) {
    for (std::size_t frame = 0; frame < kFrames; ++frame) {
      const std::int32_t value = shed.at(channel).at(frame);
      const auto error = static_cast<double>(value - was.at(channel).at(frame));
      whole = whole && value % kStep == 0;
      near = near && std::abs(error) <= 1.5 * kStep;
      sum += error;
      squares += error * error;
    }
  }
  const double count = 2.0 * kFrames;
  FOC_CHECK(whole && near);
  FOC_CHECK(std::abs(sum / count) < kStep / 16.0);  // no bias
  const double rms = std::sqrt(squares / count) / kStep;
  FOC_CHECK(rms > 0.45 && rms < 0.55);  // rounding and TPDF: a twelfth and a sixth of a step squared
}

FOC_TEST(a_block_with_no_more_bits_than_kept_is_left_as_it_is) {
  constexpr unsigned kSixteen = 16;
  constexpr std::int32_t kPad = 256;  // 16-bit sound in a 24-bit stream
  std::vector<std::vector<std::int32_t>> sixteen = music(20'000.0);
  for (std::vector<std::int32_t>& samples : sixteen) {
    for (std::int32_t& sample : samples) {
      sample *= kPad;
    }
  }
  const std::vector<std::vector<std::int32_t>> was = sixteen;
  BitShed(kTwentyFour, kSixteen).apply(sixteen, kFrames);
  FOC_CHECK(sixteen == was);
  std::vector<std::vector<std::int32_t>> silence(2, std::vector<std::int32_t>(kFrames));
  BitShed(kTwentyFour, 8).apply(silence, kFrames);
  FOC_CHECK(silence == std::vector<std::vector<std::int32_t>>(2, std::vector<std::int32_t>(kFrames)));
  // Nothing to keep fewer of: off.
  FOC_CHECK(!BitShed(kTwentyFour, 0).on() && !BitShed(kTwentyFour, kTwentyFour).on());
  FOC_CHECK(BitShed(kTwentyFour, 1).keep() == BitShed::kLeastKept);
}

FOC_TEST(a_shed_block_stays_in_range_at_full_scale) {
  constexpr unsigned kKeep = 8;
  constexpr auto kStep = static_cast<std::int32_t>(std::uint32_t{1} << (kTwentyFour - kKeep));
  constexpr auto kTop = static_cast<std::int32_t>((std::uint32_t{1} << (kTwentyFour - 1)) - 1);
  std::vector<std::vector<std::int32_t>> loud(2, std::vector<std::int32_t>(kFrames));
  for (std::size_t frame = 0; frame < kFrames; ++frame) {
    loud.at(0).at(frame) = frame % 2 == 0 ? kTop : -kTop - 1;
    loud.at(1).at(frame) = frame % 2 == 0 ? -kTop - 1 : kTop;
  }
  BitShed(kTwentyFour, kKeep).apply(loud, kFrames);
  bool inside = true;
  for (const std::vector<std::int32_t>& samples : loud) {
    for (const std::int32_t sample : samples) {
      inside = inside && sample >= -kTop - 1 && sample <= kTop + 1 - kStep && sample % kStep == 0;
    }
  }
  FOC_CHECK(inside);
}

FOC_TEST(a_shed_is_the_same_from_every_start) {
  std::vector<std::vector<std::int32_t>> one = music(1'000'000.0);
  std::vector<std::vector<std::int32_t>> two = one;
  BitShed(kTwentyFour, 10).apply(one, kFrames);
  BitShed(kTwentyFour, 10).apply(two, kFrames);
  FOC_CHECK(one == two);
}

}  // namespace
