// The FLAC encoder's short blocks (512 frames, for a shed sound): told in the stream header and in
// each frame's, a little dearer than the long ones lossless - and the shed sound far cheaper, its
// low bits left out of every block. (That such streams decode is checked with the reference
// decoder: foc_flac --short --keep N.)
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

#include "core/flac/encoder.h"
#include "testing.h"

namespace {

using foc::FlacEncoder;

constexpr std::uint32_t kRate = 48000;
constexpr std::uint16_t kTwentyFour = 24;
constexpr std::size_t kFrames = FlacEncoder::kBlockSize * 8;

// Two channels of tones at 24 bits, with noise of each one's own down to the lowest bits.
std::vector<std::int32_t> sound() {
  std::vector<std::int32_t> interleaved;
  interleaved.reserve(kFrames * 2);
  std::uint32_t noise = 4242;
  for (std::size_t frame = 0; frame < kFrames; ++frame) {
    constexpr double kTurn = 2.0 * std::numbers::pi;
    const double time = static_cast<double>(frame) / kRate;
    for (std::size_t channel = 0; channel < 2; ++channel) {
      const double tone =
          2'000'000.0 * std::sin(kTurn * (180.0 + (140.0 * static_cast<double>(channel))) * time);
      noise = (noise * 1664525U) + 1013904223U;
      interleaved.push_back(static_cast<std::int32_t>(std::lround(tone)) +
                            (static_cast<std::int32_t>(noise >> 18U) - 8192));
    }
  }
  return interleaved;
}

std::vector<std::byte> encoded(const std::vector<std::int32_t>& interleaved, bool short_blocks,
                               std::uint8_t keep_bits) {
  FlacEncoder encoder(FlacEncoder::Format{.sample_rate = kRate,
                                          .channels = 2,
                                          .bits_per_sample = kTwentyFour,
                                          .short_blocks = short_blocks,
                                          .keep_bits = keep_bits});
  std::vector<std::byte> out;
  encoder.write(interleaved, out);
  encoder.finish(out);
  return out;
}

FOC_TEST(flac_short_blocks_are_told_in_both_headers) {
  const FlacEncoder encoder(FlacEncoder::Format{
      .sample_rate = kRate, .channels = 2, .bits_per_sample = kTwentyFour, .short_blocks = true});
  FOC_CHECK(encoder.block_size() == FlacEncoder::kShortBlockSize);
  const std::vector<std::byte> header = encoder.stream_header();
  constexpr std::size_t kSmallest = 8;  // "fLaC", the block's own header, then STREAMINFO
  const auto at = [&header](std::size_t index) { return std::to_integer<unsigned>(header.at(index)); };
  FOC_CHECK(((at(kSmallest) << 8U) | at(kSmallest + 1)) == FlacEncoder::kShortBlockSize);
  FOC_CHECK(((at(kSmallest + 2) << 8U) | at(kSmallest + 3)) == FlacEncoder::kShortBlockSize);
  const std::vector<std::byte> frames = encoded(sound(), true, 0);
  constexpr unsigned kCode512 = 9;
  FOC_CHECK(std::to_integer<unsigned>(frames.at(0)) == 0xFFU &&
            std::to_integer<unsigned>(frames.at(1)) == 0xF8U);
  FOC_CHECK((std::to_integer<unsigned>(frames.at(2)) >> 4U) == kCode512);
}

FOC_TEST(flac_short_blocks_cost_little_more_and_a_shed_far_less) {
  const std::vector<std::int32_t> music = sound();
  const std::size_t long_lossless = encoded(music, false, 0).size();
  const std::size_t short_lossless = encoded(music, true, 0).size();
  FOC_CHECK(short_lossless >= long_lossless && short_lossless <= long_lossless + (long_lossless / 10));
  FOC_CHECK(encoded(music, true, kTwentyFour).size() == short_lossless);  // (all the bits kept: lossless)
  const std::size_t shed = encoded(music, true, 12).size();
  FOC_CHECK(shed < short_lossless / 2);
}

}  // namespace
