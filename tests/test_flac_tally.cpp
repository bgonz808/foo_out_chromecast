// The FLAC encoder's tally (FlacEncoder::Tally), the live figures' source: the bytes of its frames,
// and the bits its samples kept - 24 for 24-bit sound, 16 for 16-bit sound in a 24-bit stream,
// fewer where the sound was shed; silence left out.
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
constexpr std::size_t kFrames = FlacEncoder::kBlockSize * 4;

// Two channels of a tone with noise, `shift` low bits zero (a narrower source), interleaved.
std::vector<std::int32_t> sound(unsigned shift) {
  std::vector<std::int32_t> interleaved;
  std::uint32_t noise = 4242;
  for (std::size_t frame = 0; frame < kFrames; ++frame) {
    const double time = static_cast<double>(frame) / kRate;
    for (std::size_t channel = 0; channel < 2; ++channel) {
      noise = (noise * 1664525U) + 1013904223U;
      const double tone = 2'000'000.0 * std::sin(2.0 * std::numbers::pi * 440.0 * time);
      const std::int32_t value =
          static_cast<std::int32_t>(std::lround(tone)) + static_cast<std::int32_t>(noise >> 18U);
      const std::uint32_t low = (1U << shift) - 1U;  // the bits a narrower source has zero
      interleaved.push_back(static_cast<std::int32_t>(static_cast<std::uint32_t>(value) & ~low));
    }
  }
  return interleaved;
}

FlacEncoder::Tally tally_of(const std::vector<std::int32_t>& interleaved, std::uint8_t level,
                            std::vector<std::byte>& out) {
  FlacEncoder encoder(FlacEncoder::Format{.sample_rate = kRate,
                                          .channels = 2,
                                          .bits_per_sample = kTwentyFour,
                                          .short_blocks = level != 0,
                                          .shed_level = level});
  encoder.write(interleaved, out);
  return encoder.tally();
}

double kept(const FlacEncoder::Tally& tally) {
  return static_cast<double>(tally.kept_bit_frames) / static_cast<double>(tally.counted_frames);
}

FOC_TEST(flac_tally_counts_frames_bytes_and_the_bits_kept) {
  std::vector<std::byte> out;
  const FlacEncoder::Tally whole = tally_of(sound(0), 0, out);
  FOC_CHECK(whole.frames == kFrames);
  FOC_CHECK(whole.bytes == out.size());
  FOC_CHECK(whole.block == FlacEncoder::kBlockSize);
  FOC_CHECK(whole.level == 0);
  FOC_CHECK(kept(whole) == 24.0);
  out.clear();
  FOC_CHECK(kept(tally_of(sound(8), 0, out)) == 16.0);  // 16-bit sound in the 24-bit stream
}

FOC_TEST(flac_tally_shows_the_shed_and_leaves_out_silence) {
  std::vector<std::byte> out;
  const FlacEncoder::Tally shed = tally_of(sound(0), 4, out);
  FOC_CHECK(shed.level == 4);
  FOC_CHECK(shed.block == FlacEncoder::kShortBlockSize);
  FOC_CHECK(kept(shed) < 20.0);
  std::vector<std::int32_t> with_silence = sound(0);
  with_silence.resize(with_silence.size() + (FlacEncoder::kBlockSize * 2 * 2), 0);  // two silent blocks
  out.clear();
  const FlacEncoder::Tally quiet = tally_of(with_silence, 0, out);
  FOC_CHECK(quiet.frames == kFrames + (FlacEncoder::kBlockSize * 2));
  FOC_CHECK(quiet.counted_frames == kFrames * 2);  // (two channels)
}

}  // namespace
