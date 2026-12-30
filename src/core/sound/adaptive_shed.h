// Audio rate shedding that adapts: each 512-frame block of each channel loses as many low bits as its
// own sound hides. Our own implementation of the method David Robinson published as lossyFLAC
// (Hydrogenaudio, 2007), as Nick Currie developed it in lossyWAV, with noise shaping after Sebastian
// Gesemann's. No lossyWAV code was used; its levels were fitted from outside, to lossyWAV 1.4.2's
// choices on four 30 s test clips (2026-12-25): the same bits as its in 69-87% of blocks.
//
// For each block and channel:
//  - the sound's spectrum at 32, 64 and 1024 frames (at 44.1 and 48 kHz; at higher rates as long in
//    time): Hann windows, each with its DC taken out; the short ones every half length through the
//    block, the long one ending with it. No look-ahead, so a block is shed as it comes;
//  - low frequencies read lower, by 36 dB at 20 Hz easing to none at 3.45 kHz, so that they keep
//    more, and neighboring bins averaged in pairs;
//  - from 20 Hz to 16 kHz (the top: Tuning::top_hz), the quietest pair plus a margin or the average less
//  another, the lower,
//    is the most rounding noise allowed: the bits removed are the most whose rounding noise stays
//    under it in every analysis;
//  - following the music (Tuning::follows), the top comes down under a cut the sound has had for
//    2 s (a blip over it for one block not counting), past its slope, to 12 kHz at the lowest; the
//    noise over it stays under the music below;
//  - and at most: the block's RMS in bits less a few, all but 6 (5 to 2 at the deepest levels), one
//    more than the block before -
//    and one fewer for each try at which the rounding clips more samples than the level allows;
//  - a block whose low bits are zero already as far as that (16-bit sound in a 24-bit stream) is left
//    exact, counted as having lost them: rounding there added noise and no saving (eight 16-bit clips
//    at the default level, 2026-12-26: up to 16% of blocks did, and cost 0.3-6% more, than now).
// Rounded, not dithered: the noise stays well under the sound. And shaped: the rounding error is fed
// back through a filter made from the long spectrum, so that the noise follows the sound (with
// 10 dB more room under 500 Hz than over 4 kHz, and more of it over 16 kHz) instead of lying flat
// under its quietest point. The bits are the same either way: shaping moves the noise under the
// music. At the level like lossyWAV's default (5), on four 30 s clips: 437-503 kbit/s, 1.2-2.5%
// over lossyWAV's, down from 1108-2021 lossless; the noise in a block's most exposed third of an
// octave (the median block) 2.0-3.3 dB further under the music than lossyWAV's. About 0.4% of a
// core at 44.1 kHz stereo, beside the encoder's 0.2 (2026-12-26).
#pragma once

#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "core/dsp/fourier.h"
#include "core/simd/simd.h"

namespace foc::sound {

// How the adaptive shed reads and rounds, beside its level (AdaptiveShed::Tuning).
inline constexpr std::uint32_t kShedTopHz = 16000;
struct ShedTuning {
  // The analyses' top: the quietest band under it limits the bits. The levels were fitted at 16 kHz;
  // lower sheds more of sound with little over it (a master cut at 13 kHz keeps 21-22 bits at 16,
  // sheds to 341-374 kbit/s at 12: 2026-12-26), and exposes the treble's worst moments.
  std::uint32_t top_hz = kShedTopHz;
  // The rounding noise shaped to follow the sound (else flat, under its quietest point): the same
  // bits either way, the noise further under the music.
  bool shaped = true;
  // The top follows the music: where the sound has nothing from a point under the top up (a master
  // cut there), the analyses stop under that point's slope, at 12 kHz or over, and the noise over it
  // stays under the music below. Sound up to the top is shed as without it, to the bit.
  bool follows = false;
  friend constexpr bool operator==(const ShedTuning&, const ShedTuning&) = default;
};

class AdaptiveShed {
 public:
  static constexpr std::size_t kBlock = 512;  // the encoder's short block (FlacEncoder::kShortBlockSize)
  static constexpr unsigned kLevels = 11;     // 1, the finest, to 11: about 5 dB of noise margin apart
  static constexpr std::size_t kOrder = 32;   // of the noise-shaping filter

  using Tuning = ShedTuning;
  static constexpr std::uint32_t kTopHz = kShedTopHz;

  // For `channels` channels of `bits_per_sample` (16 or 24) at `sample_rate`. `level` 1 to kLevels;
  // 0 (or more) sheds nothing.
  AdaptiveShed(std::uint32_t sample_rate, std::size_t channels, unsigned bits_per_sample, unsigned level,
               Tuning tuning = {});

  [[nodiscard]] bool on() const noexcept { return level_ != 0; }

  // The level from the next block on (0, or more than kLevels: none). Turned on, it starts afresh:
  // what it heard before is forgotten (its first block reads less of the sound's masking than there
  // is, and so keeps more bits). From one level to another it goes on from where it was. Its tables
  // are made the first time it is on.
  void set_level(unsigned level);
  // Another tuning from the next block on, the level kept and what it heard before with it (a running
  // stream's Apply): the analyses read to a new top, a following top starts again at it, and noise no
  // longer shaped is flat from there. Only the rounding changed: the top goes on as it was.
  void retune(Tuning tuning);

  // One block, in place: the first `frames` samples of each channel (sign-extended to 32 bits). Only
  // whole blocks (kBlock) are shed, and remembered for the next one's analyses; a shorter one - a
  // stream's last - goes as it is.
  // Returns whether it shed the block (a whole one, at a level).
  bool apply(std::span<std::vector<std::int32_t>> channels, std::size_t frames) noexcept;

  // The low bits the last whole block lost, per channel.
  [[nodiscard]] unsigned removed(std::size_t channel) const noexcept;
  // The low bits zero in a channel's last whole block before it was shed (a 16-bit source's eight
  // in a 24-bit stream; all of them for silence): its depth guard's measure, for a tally.
  [[nodiscard]] unsigned zero_before(std::size_t channel) const noexcept;
  // How far under the music the last block's rounding noise stayed, in dB: in the band (its own
  // bands, from 100 Hz to 16 kHz, by the long analysis) where the noise came closest, the least of
  // the channels'. None if it added no noise: not shed, its low bits zero already, or no band held
  // more than the source's own rounding.
  [[nodiscard]] std::optional<double> noise_under() const noexcept { return noise_under_; }
  // The top the analyses read to in a channel's last whole block, in Hz: the tuning's (or the most
  // the rate has), or under it while it follows a cut (Tuning::follows).
  [[nodiscard]] std::uint32_t top_hz(std::size_t channel) const noexcept;
  // The same, the highest of the channels'; 0 while it sheds nothing (level 0).
  [[nodiscard]] std::uint32_t top_hz() const noexcept;
  // The top without a cut: the tuning's, or the most the rate has (0 until a level is set).
  [[nodiscard]] std::uint32_t ceiling_hz() const noexcept { return ceiling_hz_; }

 private:
  static constexpr std::size_t kMostGroups = 32;  // the following top's groups (follow())
  struct Analysis {
    explicit Analysis(std::size_t frames) : length(frames), fourier(frames) {}
    std::size_t length;
    dsp::RealFourier fourier;
    std::size_t first_bin = 0;  // 20 Hz ...
    std::size_t last_bin = 0;   // ... to 16 kHz (inclusive)
    simd::Vector<double> window;
    std::vector<double> skew;      // per bin from first_bin: the low frequencies' reading lowered
    double rounding_decibels = 0;  // how this analysis reads the rounding noise of a step of 1
  };
  struct Band {  // of the shaping target, in the long analysis's bins
    std::size_t first = 0;
    std::size_t last = 0;  // (inclusive)
    double centre = 0;
    double width = 0;
    double room = 0;   // dB less noise than sound wanted here, over what the treble gets
    double reach = 0;  // 1 / the Hz to the next band's centre (0 for the last band)
  };
  struct Channel {
    std::vector<double> history;          // the last frames before the block, as they came
    std::array<double, kOrder> noise{};   // the last noise added, oldest first
    std::array<double, kOrder> filter{};  // the shaping filter: noise n follows n - sum(filter[k] n[-1-k])
    unsigned removed = 0;
    unsigned zero_before = 0;  // (zero_before())
    std::uint32_t top_hz = 0;  // (top_hz())
    double step = 1.0;
    // The following top's groups, each one's blocks in a row empty and in a row under its knee
    // (follow()), up to hold_; and a bit each, the groups over the empty mark the block before.
    std::array<std::uint16_t, kMostGroups> empty_for{};
    std::array<std::uint16_t, kMostGroups> under_for{};
    std::uint32_t heard = 0;
  };

  void build();    // the analyses and the tables, for channel_count_
  void fit_top();  // the analyses' last bins and skews, the ceiling and the following top's groups: tuning_'s
  // The analyses' limit for the block in signal_, the channel's (`spare` its low bits zero already).
  [[nodiscard]] int allowed_bits(Channel& channel, unsigned spare) noexcept;
  void read_long() noexcept;                               // the long analysis's transform of it, and power_
  [[nodiscard]] int long_bits() noexcept;                  // what the long analysis allows, to its reading_
  void follow(Channel& channel, unsigned spare) noexcept;  // reading_ and the channel's top, from power_
  [[nodiscard]] int over_top_bits() noexcept;              // the most the noise over that top allows
  [[nodiscard]] std::size_t last_band_read() const noexcept;  // the last band wholly under the top
  void band_levels() noexcept;                                // band_levels_, from power_
  void make_target() noexcept;                                // target_, from band_levels
  void make_filter(Channel& channel) noexcept;                // from target_ (made first)
  // Rounds the block to `bits` low bits zero (fewer, while it clips too much), or leaves it as it is
  // at `spare` or fewer - the bits zero in it already. The bits it then has zero.
  [[nodiscard]] unsigned round_block(Channel& channel, std::span<std::int32_t> samples, unsigned bits,
                                     unsigned spare) noexcept;
  // Into noise_under_, from band_levels_ and target_: the bands to the channel's top.
  void note_noise(unsigned removed, std::uint32_t top_hz) noexcept;

  std::uint32_t sample_rate_;
  unsigned bits_;
  std::size_t channel_count_;  // 0: a format it does not shed
  Tuning tuning_;
  unsigned level_ = 0;
  std::size_t history_ = 0;  // frames kept before each block: the long analysis less a block
  std::vector<Analysis> analyses_;
  std::vector<Band> bands_;
  std::vector<Channel> channels_;
  simd::Vector<double> signal_;             // history_ then the block, of the channel at hand
  simd::Vector<double> windowed_;           // what is transformed (up to the long length), aligned
  std::vector<std::complex<double>> bins_;  // its transform (up to the long length's half, and one)
  simd::Vector<double> power_;              // the long analysis's power, bins 0 to length/2 (and kLanes)
  // The following top (Tuning::follows): groups of kLanes of the long analysis's bins, the first at or
  // under 12 kHz, to the top; read against the music from 8 kHz to them. groups_ 0: it does not follow
  // (not asked, or a top at 12 kHz or under).
  std::size_t group_first_ = 0;
  std::size_t groups_ = 0;
  std::size_t reference_first_ = 0;
  std::size_t lowest_bin_ = 0;  // the long analysis's last bin at the lowest top
  std::uint16_t hold_ = 1;      // blocks a group stays empty before the top comes down past it
  std::array<double, kMostGroups> group_power_{};
  std::array<std::size_t, 3> reading_{};  // the bins each analysis reads this block, from its first
  std::uint32_t ceiling_hz_ = 0;          // the top while there is no cut
  std::vector<double> band_levels_;       // per band, dB: the long analysis's mean power a bin
  std::vector<double> target_;            // per band, dB
  std::vector<double> slopes_;            // per band, dB a Hz to the next band's centre
  // The shaping spectrum's bins 0 to the long length's half, and kLanes - 1 more: each one's band
  // (the last whose centre is at or under it), and its Hz past that centre (0 under the first, and
  // in the last band).
  std::vector<std::uint32_t> bin_bands_;
  simd::Vector<double> bin_offsets_;
  std::vector<double> noise_;          // a 0, kOrder past noise values, then the block's (in steps)
  std::vector<double> rounded_;        // the block rounded (in steps), before it is kept
  std::vector<simd::Doubles> lanes_;   // the short analyses' windows, side by side
  std::optional<double> noise_under_;  // (noise_under)
};

}  // namespace foc::sound
