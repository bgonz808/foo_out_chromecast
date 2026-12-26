// A small FLAC encoder for one job: turning the live PCM stream into FLAC as it is
// produced. Lossless, about level 4 to 5 of the reference encoder in effort and
// result: per-block linear prediction up to order 8, all four stereo
// decorrelations tried, partitioned Rice coding. Lossless unless told to shed bits
// (core/sound/bit_shed.h, core/sound/adaptive_shed.h): then in short blocks, each shed on its own.
//
// Deliberately narrow: 1 or 2 channels, 16 or 24 bits, two block sizes, no seeking,
// no metadata beyond the mandatory stream header, unknown total length. Whatever it
// writes is ordinary FLAC and is checked against the reference decoder.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "core/simd/simd.h"
#include "core/sound/adaptive_shed.h"
#include "core/sound/bit_shed.h"

namespace foc {

class FlacEncoder {
 public:
  static constexpr std::size_t kBlockSize = 4096;      // frames
  static constexpr std::size_t kShortBlockSize = 512;  // the blocks a sound shed is fitted to

  struct Format {
    std::uint32_t sample_rate = 0;
    std::uint16_t channels = 0;         // 1 or 2
    std::uint16_t bits_per_sample = 0;  // 16 or 24
    bool short_blocks = false;          // kShortBlockSize, not kBlockSize
    std::uint8_t keep_bits = 0;         // 0: lossless; else bits a sample at most (sound::BitShed)
    std::uint8_t shed_level = 0;        // 0: none; else sound::AdaptiveShed's level (keep_bits then unused)
  };

  explicit FlacEncoder(const Format& format);
  ~FlacEncoder();
  FlacEncoder(const FlacEncoder&) = delete;
  FlacEncoder& operator=(const FlacEncoder&) = delete;
  FlacEncoder(FlacEncoder&&) = delete;
  FlacEncoder& operator=(FlacEncoder&&) = delete;

  // The arithmetic loops exist in several builds - for any x86 processor, for
  // SSE4.1 and for AVX2 - and the best one this processor supports is used. Tests
  // pin one to check that they all produce valid streams. Process-wide, and the
  // adaptive shed's too (core/simd/simd.h).
  using InstructionSet = simd::InstructionSet;
  static void set_instruction_set(InstructionSet set) noexcept;
  // The set in use: "baseline", "sse4.1" or "avx2".
  [[nodiscard]] static const char* instruction_set_name() noexcept;

  // "fLaC" and the stream description. Goes out once, before any audio.
  [[nodiscard]] std::vector<std::byte> stream_header() const;

  // Takes interleaved samples (whole frames; each sample sign-extended to 32 bits)
  // and appends every complete block, encoded, to `out`. A partial block is kept
  // for the next call.
  void write(std::span<const std::int32_t> interleaved, std::vector<std::byte>& out);

  // The same, straight from little-endian PCM bytes of the stream's own sample
  // width (whole frames): no intermediate copy of the samples.
  void write_pcm(std::span<const std::byte> pcm, std::vector<std::byte>& out);

  // Encodes whatever is left as a final, shorter block.
  void finish(std::vector<std::byte>& out);

  [[nodiscard]] std::size_t block_size() const noexcept {
    return format_.short_blocks ? kShortBlockSize : kBlockSize;
  }

 private:
  void encode_block(std::size_t frames, std::vector<std::byte>& out);

  // Working memory for a block, kept from one block to the next: a block is encoded
  // ten times a second, and asking for the memory again each time showed in traces. And
  // kept from one encoder to the next - a stream ends at a skip and the next begins - on
  // a shelf the encoders share: each new encoder grew it all again from nothing, its
  // first blocks reallocating as they went (seen in a page-fault trace, 2026-12-04).
  struct Workspace;
  struct Shelf;
  [[nodiscard]] static Shelf& shelf();
  [[nodiscard]] static std::unique_ptr<Workspace> take_workspace();
  static void keep_workspace(std::unique_ptr<Workspace> workspace) noexcept;

  Format format_;
  std::uint32_t frame_number_ = 0;
  std::vector<std::vector<std::int32_t>> pending_;  // one vector of samples per channel (the workspace's)
  std::unique_ptr<Workspace> workspace_;
  sound::BitShed shed_;
  sound::AdaptiveShed adaptive_;
};

}  // namespace foc
