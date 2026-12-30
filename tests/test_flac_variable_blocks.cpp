// The FLAC encoder's variable blocks (FlacEncoder::Format::variable_blocks): told in the stream header
// (the least and most block sizes) and in every frame (the blocking strategy, and each frame numbered
// by its first sample), 4096-frame blocks while lossless and 512 while shed, the size changed only
// between blocks. (That such streams decode is checked with the reference decoder and ffmpeg:
// foc_flac --variable --every S --level N.)
#include <algorithm>
#include <array>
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
constexpr std::uint8_t kStandard = 5;
constexpr std::size_t kLong = FlacEncoder::kBlockSize;
constexpr std::size_t kShort = FlacEncoder::kShortBlockSize;

FlacEncoder::Format variable(std::uint8_t level = 0, std::uint32_t every = 0) {
  return FlacEncoder::Format{.sample_rate = kRate,
                             .channels = 2,
                             .bits_per_sample = kTwentyFour,
                             .variable_blocks = true,
                             .shed_level = level,
                             .shed_every = every};
}

// `frames` frames of two channels of tones with noise, from frame `from` on, interleaved.
std::vector<std::int32_t> sound(std::size_t from, std::size_t frames) {
  std::vector<std::int32_t> interleaved;
  interleaved.reserve(frames * 2);
  std::uint32_t noise = 4242 + static_cast<std::uint32_t>(from);
  for (std::size_t frame = from; frame < from + frames; ++frame) {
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

struct Frame {
  unsigned sync = 0;        // the first two bytes: 0xFFF8 fixed, 0xFFF9 variable
  unsigned size_code = 0;   // the block size's code: 9 for 512, 12 for 4096
  std::uint64_t first = 0;  // the coded number: the first sample's (variable)
};

// The header of the frame at the start of `bytes`.
Frame frame_at(std::span<const std::byte> bytes) {
  constexpr unsigned kByte = 8;
  constexpr unsigned kHighHalf = 4;
  constexpr unsigned kPayload = 6;
  constexpr unsigned kPayloadMask = 0x3F;
  constexpr unsigned kTopBit = 0x80;
  const auto at = [&bytes](std::size_t index) { return std::to_integer<unsigned>(bytes[index]); };
  Frame frame{.sync = (at(0) << kByte) | at(1), .size_code = at(2) >> kHighHalf};
  // The coded number: as many leading ones in its first byte as it has bytes (none: one byte).
  const unsigned lead = at(4);
  unsigned count = 0;
  while (count < kByte && (lead & (kTopBit >> count)) != 0) {
    ++count;
  }
  const unsigned extra = count == 0 ? 0 : count - 1;
  frame.first = lead & ((kTopBit >> count) - 1);
  for (unsigned index = 1; index <= extra; ++index) {
    frame.first = (frame.first << kPayload) | (at(4 + index) & kPayloadMask);
  }
  return frame;
}

// Encodes `frames` frames from `from` on; the frames' headers it wrote.
std::vector<Frame> write(FlacEncoder& encoder, std::size_t from, std::size_t frames) {
  std::vector<Frame> written;
  const std::vector<std::int32_t> samples = sound(from, frames);
  // A block at a time, so that each frame's start is known.
  std::size_t done = 0;
  while (done < frames) {
    const std::size_t block = std::min(encoder.block_size(), frames - done);
    std::vector<std::byte> out;
    encoder.write(std::span(samples).subspan(done * 2, block * 2), out);
    if (!out.empty()) {
      written.push_back(frame_at(out));
    }
    done += block;
  }
  return written;
}

FOC_TEST(flac_variable_blocks_are_told_in_the_stream_header) {
  const FlacEncoder encoder(variable());
  const std::vector<std::byte> header = encoder.stream_header();
  const auto at = [&header](std::size_t index) { return std::to_integer<unsigned>(header.at(index)); };
  constexpr std::size_t kInfo = 8;                              // "fLaC", then the block's own header
  FOC_CHECK(((at(kInfo) << 8U) | at(kInfo + 1)) == kShort);     // the least block size
  FOC_CHECK(((at(kInfo + 2) << 8U) | at(kInfo + 3)) == kLong);  // the most
}

FOC_TEST(flac_variable_blocks_follow_the_shed_level) {
  FlacEncoder encoder(variable());
  FOC_CHECK(encoder.block_size() == kLong);
  std::vector<Frame> frames = write(encoder, 0, kLong);
  encoder.set_shed_level(kStandard);
  FOC_CHECK(encoder.block_size() == kShort);
  for (const Frame& frame : write(encoder, kLong, 3 * kShort)) {
    frames.push_back(frame);
  }
  encoder.set_shed_level(0);
  FOC_CHECK(encoder.block_size() == kLong);
  for (const Frame& frame : write(encoder, kLong + (3 * kShort), kLong)) {
    frames.push_back(frame);
  }
  FOC_CHECK(frames.size() == 5);
  constexpr unsigned kVariable = 0xFFF9;
  constexpr unsigned kCode512 = 9;
  constexpr unsigned kCode4096 = 12;
  const std::array<std::uint64_t, 5> firsts{0, kLong, kLong + kShort, kLong + (2 * kShort),
                                            kLong + (3 * kShort)};
  const std::array<unsigned, 5> codes{kCode4096, kCode512, kCode512, kCode512, kCode4096};
  for (std::size_t index = 0; index < frames.size() && index < firsts.size(); ++index) {
    FOC_CHECK(frames.at(index).sync == kVariable);
    FOC_CHECK(frames.at(index).first == firsts.at(index));
    FOC_CHECK(frames.at(index).size_code == codes.at(index));
  }
}

FOC_TEST(flac_variable_blocks_change_size_only_between_blocks) {
  FlacEncoder encoder(variable());
  std::vector<std::byte> out;
  const std::vector<std::int32_t> some = sound(0, 100);
  encoder.write(some, out);
  encoder.set_shed_level(kStandard);  // a block begun: it is finished at its own size
  FOC_CHECK(encoder.block_size() == kLong);
  FOC_CHECK(encoder.shed_level() == 0);
  const std::vector<std::int32_t> rest = sound(100, kLong - 100);
  encoder.write(rest, out);
  FOC_CHECK(encoder.block_size() == kShort);
  FOC_CHECK(encoder.shed_level() == kStandard);
}

FOC_TEST(flac_shed_every_turns_the_shed_off_and_on) {
  constexpr std::uint32_t kEvery = 2 * kLong;
  FlacEncoder encoder(variable(kStandard, kEvery));
  FOC_CHECK(encoder.block_size() == kLong);  // off first
  const std::vector<Frame> frames = write(encoder, 0, std::size_t{3} * kEvery);
  // Off: two long blocks; on: sixteen short ones; off again: two long.
  FOC_CHECK(frames.size() == 2 + 16 + 2);
  std::size_t shorts = 0;
  for (std::size_t index = 0; index < frames.size(); ++index) {
    const bool short_block = frames.at(index).size_code == 9;
    shorts += short_block ? 1 : 0;
    FOC_CHECK(short_block == (index >= 2 && index < 18));
  }
  FOC_CHECK(shorts == 16);
}

FOC_TEST(flac_step_every_steps_the_level_up_and_back) {
  constexpr std::uint8_t kTop = 3;
  FlacEncoder encoder(FlacEncoder::Format{.sample_rate = kRate,
                                          .channels = 2,
                                          .bits_per_sample = kTwentyFour,
                                          .short_blocks = true,
                                          .shed_level = kTop,
                                          .step_every = 2 * kShort});
  // Two blocks a step: 0 up to 3, back down to 0, and up again; the blocks stay short.
  constexpr std::array<std::uint8_t, 16> kLevels{0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 1, 1, 0, 0, 1, 1};
  std::vector<std::byte> out;
  for (std::size_t block = 0; block < kLevels.size(); ++block) {
    FOC_CHECK(encoder.shed_level() == kLevels.at(block));
    FOC_CHECK(encoder.block_size() == kShort);
    encoder.write(sound(block * kShort, kShort), out);
  }
}

FOC_TEST(flac_fixed_blocks_are_numbered_by_frame) {
  FlacEncoder encoder(
      FlacEncoder::Format{.sample_rate = kRate, .channels = 2, .bits_per_sample = kTwentyFour});
  const std::vector<Frame> frames = write(encoder, 0, 3 * kLong);
  FOC_CHECK(frames.size() == 3);
  for (std::size_t index = 0; index < frames.size(); ++index) {
    FOC_CHECK(frames.at(index).sync == 0xFFF8);
    FOC_CHECK(frames.at(index).first == index);
  }
}

// The test switch (Format::first_sample) with fixed blocks: numbered from the frame that sample falls in.
FOC_TEST(flac_fixed_blocks_can_be_numbered_from_far_on) {
  constexpr std::uint64_t kFifth = 5;
  FlacEncoder encoder(FlacEncoder::Format{.sample_rate = kRate,
                                          .channels = 2,
                                          .bits_per_sample = kTwentyFour,
                                          .first_sample = (kFifth * kLong) + 7});
  const std::vector<Frame> frames = write(encoder, 0, 2 * kLong);
  FOC_CHECK(frames.size() == 2);
  FOC_CHECK(frames.at(0).sync == 0xFFF8);
  FOC_CHECK(frames.at(0).first == kFifth);
  FOC_CHECK(frames.at(1).first == kFifth + 1);
}

}  // namespace
