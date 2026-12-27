// The FLAC encoder's tally (FlacEncoder::Tally), the live figures' source: the bytes of its frames,
// and the bits its samples kept - 24 for 24-bit sound, 16 for 16-bit sound in a 24-bit stream,
// fewer where the sound was shed; silence left out - and those they had before the shed.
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
std::vector<std::int32_t> sound(unsigned shift, std::size_t frames = kFrames) {
  std::vector<std::int32_t> interleaved;
  std::uint32_t noise = 4242;
  for (std::size_t frame = 0; frame < frames; ++frame) {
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

double had(const FlacEncoder::Tally& tally) {
  return static_cast<double>(tally.source_bit_frames) / static_cast<double>(tally.counted_frames);
}

double headroom(const FlacEncoder::Tally& tally) {
  return static_cast<double>(tally.headroom_bit_frames) / static_cast<double>(tally.counted_frames);
}

FOC_TEST(flac_tally_counts_frames_bytes_and_the_bits_kept) {
  std::vector<std::byte> out;
  const FlacEncoder::Tally whole = tally_of(sound(0), 0, out);
  FOC_CHECK(whole.frames == kFrames);
  FOC_CHECK(whole.bytes == out.size());
  FOC_CHECK(whole.block == FlacEncoder::kBlockSize);
  FOC_CHECK(whole.level == 0);
  FOC_CHECK(kept(whole) == 24.0);
  FOC_CHECK(had(whole) == 24.0);
  // (The tone and its noise peak under 2^21 in every block: 22 bits with the sign, 2 unused.)
  FOC_CHECK(headroom(whole) == 2.0);
  out.clear();
  const FlacEncoder::Tally narrow = tally_of(sound(8), 0, out);  // 16-bit sound in the 24-bit stream
  FOC_CHECK(kept(narrow) == 16.0);
  FOC_CHECK(had(narrow) == 16.0);
}

FOC_TEST(flac_tally_tells_the_shed_from_a_narrower_source) {
  std::vector<std::byte> out;
  const FlacEncoder::Tally wide = tally_of(sound(0), 4, out);
  FOC_CHECK(had(wide) == 24.0);
  FOC_CHECK(kept(wide) < had(wide));
  out.clear();
  const FlacEncoder::Tally narrow = tally_of(sound(8), 4, out);
  FOC_CHECK(had(narrow) == 16.0);  // the pad is not counted as shed
  FOC_CHECK(kept(narrow) < 16.0);
  FOC_CHECK(headroom(narrow) == 2.0);  // the shed leaves the top as it was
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

FOC_TEST(flac_tally_closes_the_sound_a_second_at_a_time) {
  // 2.5 s in 4096-frame blocks: a second closes with the 12th block (49,152 frames), the next with the 24th.
  std::vector<std::byte> out;
  const FlacEncoder::Tally whole = tally_of(sound(0, (std::size_t{kRate} * 5) / 2), 0, out);
  FOC_CHECK(whole.seconds_closed == 2);
  for (std::size_t second = 0; second < 2; ++second) {
    const FlacEncoder::Tally::Second& closed = whole.seconds.at(second);
    FOC_CHECK(closed.kept_tenths == 240);
    FOC_CHECK(closed.source_tenths == 240);
    FOC_CHECK(closed.headroom_tenths == 20);
    FOC_CHECK(closed.kbps > 0 && closed.kbps < 2304);               // (under the stream's rate uncompressed)
    FOC_CHECK(closed.noise_under == FlacEncoder::Tally::kNoNoise);  // (lossless: none added)
  }
  out.clear();
  const FlacEncoder::Tally shed = tally_of(sound(8, (std::size_t{kRate} * 5) / 2), 4, out);
  FOC_CHECK(shed.seconds_closed == 2);  // (94 blocks of 512 a second)
  FOC_CHECK(shed.seconds.at(1).source_tenths == 160);
  FOC_CHECK(shed.seconds.at(1).kept_tenths < 160);
  FOC_CHECK(shed.seconds.at(1).kbps < whole.seconds.at(1).kbps);
  // The shed's noise, the second's median block: under the music, and further at a finer level.
  out.clear();
  const FlacEncoder::Tally finer = tally_of(sound(8, (std::size_t{kRate} * 5) / 2), 1, out);
  const std::uint8_t standard = shed.seconds.at(1).noise_under;
  FOC_CHECK(standard != FlacEncoder::Tally::kNoNoise && standard > 0);
  FOC_CHECK(finer.seconds.at(1).noise_under > standard);
}

}  // namespace
