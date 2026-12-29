// The FLAC encoder's tally (FlacEncoder::Tally), the live figures' source: the bytes of its frames,
// and the bits its samples kept - 24 for 24-bit sound, 16 for 16-bit sound in a 24-bit stream,
// fewer where the sound was shed; silence left out - and those they had before the shed.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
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

FOC_TEST(flac_tally_shows_the_shed_top_following_a_cut) {
  // A tone alone, nothing but its rounding over 12 kHz: following, the top comes down after 2 s (by the
  // third second's last block), to 12 kHz or a little over; not following, it stays.
  std::vector<std::int32_t> tone;
  constexpr std::size_t kTone = (std::size_t{kRate} * 7) / 2;
  for (std::size_t frame = 0; frame < kTone; ++frame) {
    const double time = static_cast<double>(frame) / kRate;
    const auto value =
        static_cast<std::int32_t>(std::lround(2'000'000.0 * std::sin(2.0 * std::numbers::pi * 440.0 * time)));
    tone.insert(tone.end(), {value, value});
  }
  const auto tally_following = [&tone](bool follows) {
    FlacEncoder encoder(FlacEncoder::Format{.sample_rate = kRate,
                                            .channels = 2,
                                            .bits_per_sample = kTwentyFour,
                                            .short_blocks = true,
                                            .shed_level = 4,
                                            .shed_tuning = {.follows = follows}});
    std::vector<std::byte> out;
    encoder.write(tone, out);
    return encoder.tally();
  };
  const FlacEncoder::Tally following = tally_following(true);
  FOC_CHECK(following.seconds_closed == 3);
  FOC_CHECK(following.ceiling_hz == 16000);
  FOC_CHECK(following.top_hz >= 12000 && following.top_hz < 13000);
  FOC_CHECK(following.lowered_frames > 0 && following.lowered_frames < std::uint64_t{kRate} * 2);
  FOC_CHECK(following.seconds.at(0).top_hundreds == 160);
  FOC_CHECK(following.seconds.at(2).top_hundreds == (following.top_hz + 50) / 100);
  const FlacEncoder::Tally fixed = tally_following(false);
  FOC_CHECK(fixed.top_hz == 16000 && fixed.ceiling_hz == 16000 && fixed.lowered_frames == 0);
  FOC_CHECK(fixed.seconds.at(2).top_hundreds == 160);
}

FOC_TEST(flac_shed_retuned_in_a_running_stream) {
  // A running stream's Apply (FlacEncoder::retune_shed): the level from the next block, a new top at
  // once, a following top from there; in long fixed blocks the sound stays lossless.
  std::vector<std::int32_t> tone;
  constexpr std::size_t kTone = (std::size_t{kRate} * 7) / 2;
  for (std::size_t frame = 0; frame < kTone; ++frame) {
    const double time = static_cast<double>(frame) / kRate;
    const auto value =
        static_cast<std::int32_t>(std::lround(2'000'000.0 * std::sin(2.0 * std::numbers::pi * 440.0 * time)));
    tone.insert(tone.end(), {value, value});
  }
  const std::span<const std::int32_t> all(tone);
  constexpr std::size_t kSecond = std::size_t{kRate} * 2;  // (interleaved values a second)
  FlacEncoder encoder(FlacEncoder::Format{.sample_rate = kRate,
                                          .channels = 2,
                                          .bits_per_sample = kTwentyFour,
                                          .short_blocks = true,
                                          .shed_level = 4});
  std::vector<std::byte> out;
  encoder.write(all.first(kSecond + 200), out);  // a block begun
  FOC_CHECK(encoder.shed_level() == 4 && encoder.tally().ceiling_hz == 16000);
  encoder.retune_shed(6, {.top_hz = 14000});
  FOC_CHECK(encoder.shed_level() == 4);  // (its block finished at its own)
  encoder.write(all.subspan(kSecond + 200, kSecond - 200), out);
  FOC_CHECK(encoder.shed_level() == 6);
  FOC_CHECK(encoder.tally().ceiling_hz == 14000 && encoder.tally().top_hz == 14000);
  encoder.retune_shed(6, {.follows = true});  // back to 16k, following: down after its 2 s hold
  encoder.write(all.subspan(2 * kSecond), out);
  FOC_CHECK(encoder.tally().ceiling_hz == 16000);
  FOC_CHECK(encoder.tally().top_hz == 16000);  // (1.5 s: under its hold)
  FOC_CHECK(encoder.tally().seconds_closed == 3);

  FlacEncoder lossless(
      FlacEncoder::Format{.sample_rate = kRate, .channels = 2, .bits_per_sample = kTwentyFour});
  lossless.retune_shed(4, {});
  lossless.write(all.first(kSecond), out);
  FOC_CHECK(lossless.shed_level() == 0 && lossless.block_size() == FlacEncoder::kBlockSize);
  FOC_CHECK(lossless.tally().top_hz == 0);
}

}  // namespace
