// The FLAC encoder leaves out low bits that are zero throughout a channel ("wasted
// bits"): 16-bit sound in a 24-bit stream costs what it costs in a 16-bit one. (That the
// stream decodes to the same samples is checked with the reference decoder: foc_flac.)
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

#include "core/flac/encoder.h"
#include "testing.h"

namespace {

using foc::FlacEncoder;

constexpr std::uint32_t kRate = 44100;
constexpr std::size_t kFrames = FlacEncoder::kBlockSize * 6;

// Two channels of something like music at 16 bits: a few tones, and noise of each
// channel's own (noise the two share in opposite senses would make "mid" the cheap
// channel - and mid keeps one bit more in a 24-bit stream than in a 16-bit one, since
// there the sum's lowest bit travels in "side": a cost of the format, not of this).
std::vector<std::int32_t> sound() {
  std::vector<std::int32_t> interleaved;
  interleaved.reserve(kFrames * 2);
  std::uint32_t noise = 12345;
  for (std::size_t frame = 0; frame < kFrames; ++frame) {
    const double time = static_cast<double>(frame) / kRate;
    constexpr double kTurn = 2.0 * std::numbers::pi;
    const double left =
        (9000.0 * std::sin(kTurn * 220.0 * time)) + (3000.0 * std::sin(kTurn * 3520.0 * time));
    const double right =
        (8000.0 * std::sin(kTurn * 330.0 * time)) + (2500.0 * std::sin(kTurn * 1870.0 * time));
    constexpr std::uint32_t kMultiplier = 1664525;
    constexpr std::uint32_t kIncrement = 1013904223;
    noise = (noise * kMultiplier) + kIncrement;
    constexpr unsigned kTop = 24;
    constexpr int kHalf = 128;
    const int hiss_left = static_cast<int>(noise >> kTop) - kHalf;
    noise = (noise * kMultiplier) + kIncrement;
    const int hiss_right = static_cast<int>(noise >> kTop) - kHalf;
    interleaved.push_back(static_cast<std::int32_t>(std::lround(left)) + hiss_left);
    interleaved.push_back(static_cast<std::int32_t>(std::lround(right)) + hiss_right);
  }
  return interleaved;
}

std::size_t encoded_size(const std::vector<std::int32_t>& interleaved, std::uint16_t bits) {
  FlacEncoder encoder(FlacEncoder::Format{.sample_rate = kRate, .channels = 2, .bits_per_sample = bits});
  std::vector<std::byte> out;
  encoder.write(interleaved, out);
  encoder.finish(out);
  return out.size();
}

FOC_TEST(flac_16_bit_sound_in_a_24_bit_stream_costs_what_16_bits_cost) {
  constexpr std::uint16_t kSixteen = 16;
  constexpr std::uint16_t kTwentyFour = 24;
  constexpr std::int32_t kPad = 256;  // eight zero bits below every sample
  const std::vector<std::int32_t> narrow = sound();
  std::vector<std::int32_t> padded = narrow;
  for (std::int32_t& sample : padded) {
    sample *= kPad;
  }
  const std::size_t as_16 = encoded_size(narrow, kSixteen);
  const std::size_t as_24 = encoded_size(padded, kTwentyFour);
  constexpr std::size_t kFiftieth = 50;
  FOC_CHECK(as_24 <= as_16 + (as_16 / kFiftieth));  // (within 2%; with music: 0.05%)
  FOC_CHECK(as_24 >= as_16);

  // Sound that does use its low bits is not narrowed: it stays as large as it was.
  std::vector<std::int32_t> wide = padded;
  std::uint32_t noise = 777;
  for (std::int32_t& sample : wide) {
    constexpr std::uint32_t kMultiplier = 1664525;
    constexpr std::uint32_t kIncrement = 1013904223;
    noise = (noise * kMultiplier) + kIncrement;
    constexpr unsigned kTop = 24;
    sample += static_cast<std::int32_t>(noise >> kTop);
  }
  FOC_CHECK(encoded_size(wide, kTwentyFour) > as_16 + (as_16 / 4));
}

}  // namespace
