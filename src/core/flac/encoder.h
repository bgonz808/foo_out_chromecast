// A small FLAC encoder for one job: turning the live PCM stream into FLAC as it is
// produced. Lossless, about level 4 to 5 of the reference encoder in effort and
// result: per-block linear prediction up to order 8, all four stereo
// decorrelations tried, partitioned Rice coding. Lossless unless told to shed bits
// (core/sound/bit_shed.h, core/sound/adaptive_shed.h): then in short blocks, each shed on its own.
//
// Deliberately narrow: 1 or 2 channels, 16 or 24 bits, two block sizes (one a stream, or with
// variable blocks the short one while the sound is shed), no seeking, no metadata beyond the
// mandatory stream header, unknown total length. Whatever it writes is ordinary FLAC and is checked
// against the reference decoder.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "core/attributes.h"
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
    bool short_blocks = false;          // kShortBlockSize, not kBlockSize (every block)
    // Frames numbered by their first sample (FLAC's variable block size), so that the size may change
    // within the stream: kShortBlockSize while the sound is shed, kBlockSize while it is not. The
    // stream must say so from its first frame, so a stream that may ever shed is told from its start.
    bool variable_blocks = false;
    std::uint8_t keep_bits = 0;   // 0: lossless; else bits a sample at most (sound::BitShed)
    std::uint8_t shed_level = 0;  // 0: none; else sound::AdaptiveShed's level (keep_bits then unused)
    // A test switch (variable_blocks): the adaptive shed off, then at shed_level, in turns of this many
    // frames of the stream (0: always at shed_level).
    std::uint32_t shed_every = 0;
    sound::AdaptiveShed::Tuning shed_tuning{};  // the adaptive shed's top and shaping
    // A test switch: the first frame's sample number (fixed blocks: its frame number, the block that
    // sample falls in), so that a stream can be made to reach a decoder's limit (FFmpeg reads sample
    // numbers to 2^31 only) in seconds.
    std::uint64_t first_sample = 0;
    // A test switch: the adaptive shed's level stepped from 0 up to shed_level and back down, a step
    // every this many frames of the stream (shed_every then unused), to hear every level in one stream.
    std::uint32_t step_every = 0;
  };

  // What the stream carried so far: for a live figure of its rate, and of the bits its sound keeps.
  struct Tally {
    static constexpr std::uint8_t kNoNoise = 0xFF;  // (Second::noise_under)
    std::uint64_t frames = 0;                       // encoded
    std::uint64_t bytes = 0;                        // of the frames (not the stream header)
    // Bits kept a sample (the stream's less the low bits that are zero: shed, or a narrower
    // source's), times the frames they were kept for, summed over the channels; and the
    // channel-frames counted. Silence (a channel all zero) is left out: it tells nothing.
    std::uint64_t kept_bit_frames = 0;
    // The same before the shed: the bits the sound had (a 16-bit source's 16 of 24). Equal to
    // the kept ones while lossless.
    std::uint64_t source_bit_frames = 0;
    // The top bits the samples leave unused (the block's loudest under full scale), the same way:
    // the sound uses the bits from under them down to the kept ones.
    std::uint64_t headroom_bit_frames = 0;
    std::uint64_t counted_frames = 0;
    // The frames in a row the adaptive shed's top has been under its ceiling (following a cut).
    std::uint64_t lowered_frames = 0;
    std::uint32_t block = 0;       // the last block's frames
    std::uint32_t top_hz = 0;      // the adaptive shed's analysis top, the last block (0: lossless)
    std::uint32_t ceiling_hz = 0;  // its top without a cut (AdaptiveShed::ceiling_hz)
    std::uint8_t level = 0;        // the adaptive shed's level, the last block

    // Each second of the sound as it closes (whole blocks: the first that reach a second):
    // its rate and bits, for a history a second a column however the stream is read.
    struct Second {
      std::uint32_t kbps = 0;
      std::uint16_t kept_tenths = 0;    // bits kept a sample, in tenths; 0: silence
      std::uint16_t source_tenths = 0;  // before the shed
      std::uint16_t headroom_tenths = 0;
      std::uint16_t top_hundreds = 0;  // the adaptive shed's top, the second's last block, in 100 Hz
      // How far under the music the adaptive shed's noise stayed, in whole dB (its noise_under), the
      // second's median block of those it added noise to (0 if it came over); kNoNoise if none.
      std::uint8_t noise_under = kNoNoise;
      std::uint8_t level = 0;  // the adaptive shed's, the second's last block
    };
    static constexpr std::size_t kSeconds = 32;
    std::array<Second, kSeconds> seconds{};  // second n at n % kSeconds: the last kSeconds
    std::uint64_t seconds_closed = 0;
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

  // The adaptive shed's level from the next block on (0: none) - at once if no block is begun. With
  // variable_blocks the blocks are short while it sheds and long while it does not; without, only
  // the level changes.
  void set_shed_level(std::uint8_t level);
  [[nodiscard]] std::uint8_t shed_level() const noexcept { return level_now_; }
  // The adaptive shed's level and tuning from the next block on (a running stream's Apply). The
  // blocks stay as the stream began: a level only where they may be short (short_blocks,
  // variable_blocks); in long fixed blocks the sound stays lossless.
  void retune_shed(std::uint8_t level, sound::AdaptiveShed::Tuning tuning);

  [[nodiscard]] const Tally& tally() const noexcept FOC_LIFETIMEBOUND { return tally_; }

  // The block being filled: its size.
  [[nodiscard]] std::size_t block_size() const noexcept { return short_now_ ? kShortBlockSize : kBlockSize; }

 private:
  void encode_block(std::size_t frames, std::vector<std::byte>& out);
  void close_block(std::size_t frames);
  // The frame header's number: the frame's own, or with variable blocks its first sample's.
  [[nodiscard]] std::uint64_t coded_number() const noexcept {
    return format_.variable_blocks ? first_sample_ : frame_number_;
  }
  [[nodiscard]] bool short_for(std::uint8_t level) const noexcept;
  void take_shed_level();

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
  std::uint64_t first_sample_ = 0;  // of the next block (frames numbered by sample: variable_blocks)
  Tally tally_;
  // The tally's counts where the open second began.
  struct SecondBegan {
    std::uint64_t frames = 0;
    std::uint64_t bytes = 0;
    std::uint64_t kept_bit_frames = 0;
    std::uint64_t source_bit_frames = 0;
    std::uint64_t headroom_bit_frames = 0;
    std::uint64_t counted_frames = 0;
  };
  SecondBegan second_began_;
  // The second's blocks by how far under the music the shed's noise stayed, a count a whole dB
  // (more in the last), for its median: a counter a block, a pass a second.
  static constexpr std::size_t kNoiseSteps = 100;
  std::array<std::uint16_t, kNoiseSteps> noise_counts_{};
  std::uint16_t noise_blocks_ = 0;
  std::uint8_t level_now_ = 0;     // the adaptive shed's, for the block being filled
  std::uint8_t level_wanted_ = 0;  // from the next block on
  bool short_now_ = false;
  std::vector<std::vector<std::int32_t>> pending_;  // one vector of samples per channel (the workspace's)
  std::unique_ptr<Workspace> workspace_;
  sound::BitShed shed_;
  sound::AdaptiveShed adaptive_;
};

}  // namespace foc
