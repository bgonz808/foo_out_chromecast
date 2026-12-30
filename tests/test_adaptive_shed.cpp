// Audio rate shedding that adapts (core/sound/adaptive_shed.h): a shed block keeps whole steps of what
// it lost, near the sound; dense sound loses far more than a pure tone, silence and a stream's last
// short block nothing; 16-bit sound in a 24-bit stream keeps its zero low bits; the loss grows a bit a
// block at most, never past all but 6 bits (5 at levels 7 and 8, then 4, 3 and 2 to level 11); and
// the noise follows the sound's outline - louder where the sound is, not flat.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <span>
#include <vector>

#include "core/dsp/fourier.h"
#include "core/flac/encoder.h"
#include "core/simd/simd.h"
#include "core/sound/adaptive_shed.h"
#include "testing.h"

namespace {

using foc::sound::AdaptiveShed;

constexpr std::uint32_t kRate = 48000;
constexpr unsigned kTwentyFour = 24;
constexpr std::size_t kBlock = AdaptiveShed::kBlock;
constexpr std::size_t kBlocks = 64;
constexpr unsigned kStandard = 5;

using Channels = std::vector<std::vector<std::int32_t>>;

// `count` blocks of two channels: tones at `tone` (peak), and noise of each channel's own,
// uniform in +-`noise`.
Channels sound(double tone, std::int32_t noise, std::size_t count = kBlocks) {
  Channels channels(2, std::vector<std::int32_t>(count * kBlock));
  std::uint32_t state = 2024;
  for (std::size_t frame = 0; frame < count * kBlock; ++frame) {
    constexpr double kTurn = 2.0 * std::numbers::pi;
    const double time = static_cast<double>(frame) / kRate;
    for (std::size_t channel = 0; channel < 2; ++channel) {
      state = (state * 1664525U) + 1013904223U;
      const auto spread = static_cast<std::int64_t>(state >> 8U) % ((2 * std::int64_t{noise}) + 1);
      const double value = tone * std::sin(kTurn * (1000.0 + (500.0 * static_cast<double>(channel))) * time);
      channels.at(channel).at(frame) =
          static_cast<std::int32_t>(std::lround(value)) + static_cast<std::int32_t>(spread - noise);
    }
  }
  return channels;
}

// Sheds `channels` block by block; the bits each block lost, per channel (and into `tops`, if given,
// each block's top, the first channel's).
std::vector<std::vector<unsigned>> shed(AdaptiveShed& shedder, Channels& channels,
                                        std::vector<std::uint32_t>* tops = nullptr) {
  std::vector<std::vector<unsigned>> removed(channels.size());
  Channels block(channels.size(), std::vector<std::int32_t>(kBlock));
  for (std::size_t start = 0; start + kBlock <= channels.front().size(); start += kBlock) {
    for (std::size_t channel = 0; channel < channels.size(); ++channel) {
      for (std::size_t index = 0; index < kBlock; ++index) {
        block.at(channel).at(index) = channels.at(channel).at(start + index);
      }
    }
    shedder.apply(block, kBlock);
    if (tops != nullptr) {
      tops->push_back(shedder.top_hz(0));
    }
    for (std::size_t channel = 0; channel < channels.size(); ++channel) {
      for (std::size_t index = 0; index < kBlock; ++index) {
        channels.at(channel).at(start + index) = block.at(channel).at(index);
      }
      removed.at(channel).push_back(shedder.removed(channel));
    }
  }
  return removed;
}

double mean_of_last(const std::vector<unsigned>& values, std::size_t count) {
  double sum = 0.0;
  for (std::size_t index = values.size() - count; index < values.size(); ++index) {
    sum += values.at(index);
  }
  return sum / static_cast<double>(count);
}

FOC_TEST(an_adaptive_shed_keeps_whole_steps_near_the_sound) {
  const Channels was = sound(2'000'000.0, 400'000);
  Channels samples = was;
  AdaptiveShed shedder(kRate, 2, kTwentyFour, kStandard);
  FOC_CHECK(shedder.on());
  const std::vector<std::vector<unsigned>> removed = shed(shedder, samples);
  bool whole = true;
  double squares = 0.0;
  double steps = 0.0;
  for (std::size_t channel = 0; channel < 2; ++channel) {
    for (std::size_t block = 0; block < kBlocks; ++block) {
      const auto step = static_cast<std::int64_t>(std::uint64_t{1} << removed.at(channel).at(block));
      for (std::size_t index = 0; index < kBlock; ++index) {
        const std::size_t frame = (block * kBlock) + index;
        const std::int64_t value = samples.at(channel).at(frame);
        whole = whole && value % step == 0;
        const auto error = static_cast<double>(value - was.at(channel).at(frame));
        squares += error * error;
        steps += static_cast<double>(step) * static_cast<double>(step);
      }
    }
  }
  FOC_CHECK(whole);
  FOC_CHECK(mean_of_last(removed.at(0), kBlocks / 2) >= 8.0);
  FOC_CHECK(std::sqrt(squares / steps) < 2.0);  // shaped: a few steps at most, for a twelfth of one flat
}

// Each block it sheds says how far under the sound its noise stayed: further at a finer level, and
// nothing once it is off.
FOC_TEST(the_shed_tells_how_far_under_the_sound_its_noise_stays) {
  std::vector<double> medians;
  for (const unsigned level : {1U, kStandard, 7U}) {
    Channels samples = sound(2'000'000.0, 400'000);
    AdaptiveShed shedder(kRate, 2, kTwentyFour, level);
    std::vector<double> under;
    Channels block(2, std::vector<std::int32_t>(kBlock));
    for (std::size_t start = 0; start + kBlock <= samples.front().size(); start += kBlock) {
      for (std::size_t channel = 0; channel < 2; ++channel) {
        std::copy_n(samples.at(channel).begin() + static_cast<std::ptrdiff_t>(start), kBlock,
                    block.at(channel).begin());
      }
      shedder.apply(block, kBlock);
      if (const std::optional<double> noise = shedder.noise_under(); noise) {
        under.push_back(*noise);
      }
    }
    FOC_CHECK(under.size() > kBlocks / 2);
    std::ranges::sort(under);
    medians.push_back(under.at(under.size() / 2));
    shedder.set_level(0);
    shedder.apply(block, kBlock);
    FOC_CHECK(!shedder.noise_under());
  }
  FOC_CHECK(medians.at(2) > 0.0);
  FOC_CHECK(medians.at(0) > medians.at(1) && medians.at(1) > medians.at(2));
}

FOC_TEST(dense_sound_loses_far_more_than_a_pure_tone) {
  Channels dense = sound(2'000'000.0, 400'000);
  Channels tone = sound(2'000'000.0, 2);
  AdaptiveShed dense_shed(kRate, 2, kTwentyFour, kStandard);
  AdaptiveShed tone_shed(kRate, 2, kTwentyFour, kStandard);
  const double dense_bits = mean_of_last(shed(dense_shed, dense).at(0), kBlocks / 2);
  const double tone_bits = mean_of_last(shed(tone_shed, tone).at(0), kBlocks / 2);
  FOC_CHECK(tone_bits + 6.0 < dense_bits);
}

FOC_TEST(the_loss_grows_a_bit_a_block_at_most_and_keeps_six) {
  Channels samples = sound(2'000'000.0, 400'000);
  AdaptiveShed shedder(kRate, 2, kTwentyFour, 6);
  const std::vector<std::vector<unsigned>> removed = shed(shedder, samples);
  bool gentle = removed.at(0).front() <= 1;
  for (std::size_t block = 1; block < kBlocks; ++block) {
    gentle = gentle && removed.at(0).at(block) <= removed.at(0).at(block - 1) + 1;
  }
  FOC_CHECK(gentle);
  constexpr unsigned kSixteen = 16;
  Channels loud(1, std::vector<std::int32_t>(kBlocks * kBlock));
  std::uint32_t state = 99;
  for (std::int32_t& sample : loud.front()) {
    state = (state * 1664525U) + 1013904223U;
    sample = static_cast<std::int32_t>(state >> 16U) - 32768;
  }
  AdaptiveShed sixteen(kRate, 1, kSixteen, 6);
  bool kept = true;
  const std::vector<std::vector<unsigned>> sixteen_removed = shed(sixteen, loud);
  for (const unsigned bits : sixteen_removed.front()) {
    kept = kept && bits <= kSixteen - 6;
  }
  FOC_CHECK(kept);
}

FOC_TEST(the_deepest_levels_keep_5_4_3_and_2_bits) {
  // Loud 16-bit noise hides as much as any sound: each level goes to its floor, and no further.
  constexpr unsigned kSixteen = 16;
  Channels loud(1, std::vector<std::int32_t>(kBlocks * kBlock));
  std::uint32_t state = 99;
  for (std::int32_t& sample : loud.front()) {
    state = (state * 1664525U) + 1013904223U;
    sample = static_cast<std::int32_t>(state >> 16U) - 32768;
  }
  const auto most = [&loud](unsigned level) {
    Channels samples = loud;
    AdaptiveShed shedder(kRate, 1, kSixteen, level);
    const std::vector<std::vector<unsigned>> removed = shed(shedder, samples);
    return std::ranges::max(removed.front());
  };
  FOC_CHECK(most(6) == kSixteen - 6);
  FOC_CHECK(most(7) == kSixteen - 5 && most(8) == kSixteen - 5);
  FOC_CHECK(most(9) == kSixteen - 4);
  FOC_CHECK(most(10) == kSixteen - 3);
  FOC_CHECK(most(11) == kSixteen - 2);
}

FOC_TEST(silence_and_a_streams_last_short_block_are_left_as_they_are) {
  Channels silence(2, std::vector<std::int32_t>(kBlocks * kBlock));
  AdaptiveShed shedder(kRate, 2, kTwentyFour, 7);
  const std::vector<std::vector<unsigned>> removed = shed(shedder, silence);
  FOC_CHECK(silence == Channels(2, std::vector<std::int32_t>(kBlocks * kBlock)));
  FOC_CHECK(mean_of_last(removed.at(1), kBlocks) == 0.0);
  Channels music = sound(2'000'000.0, 400'000);
  AdaptiveShed again(kRate, 2, kTwentyFour, kStandard);
  (void)shed(again, music);
  Channels last = sound(2'000'000.0, 400'000, 1);
  const Channels was = last;
  again.apply(last, kBlock / 2);
  FOC_CHECK(last == was);
  AdaptiveShed off(kRate, 2, kTwentyFour, 0);
  Channels untouched = was;
  off.apply(untouched, kBlock);
  FOC_CHECK(!off.on() && untouched == was);
}

FOC_TEST(sixteen_bit_sound_in_a_24_bit_stream_keeps_its_zero_bits) {
  // 16-bit sound, its 8 low bits zero in the stream: loud blocks, then quiet ones at one of a range
  // of levels, in turn - so that some blocks' rules land at or under those 8 bits, right after a
  // loud block's noise. A block the shed changes must come out with more low bits zero than it had:
  // else it gained noise, and cost more (measured on music before the guard: 1-6% more at level 5).
  constexpr std::int32_t kStep = 256;
  constexpr unsigned kSpare = 8;
  constexpr std::size_t kEach = 4;  // blocks loud, then as many quiet
  constexpr std::array<double, 8> kQuiet{2.0, 3.0, 5.0, 8.0, 12.0, 20.0, 32.0, 50.0};
  Channels samples(2);
  for (const double level : kQuiet) {
    const Channels loud = sound(7'800.0, 1'600, kEach);
    const Channels quiet = sound(level, static_cast<std::int32_t>(level / 4.0) + 1, kEach);
    for (std::size_t channel = 0; channel < 2; ++channel) {
      for (const Channels* part : {&loud, &quiet}) {
        for (const std::int32_t value : part->at(channel)) {
          samples.at(channel).push_back(value * kStep);
        }
      }
    }
  }
  const Channels was = samples;
  AdaptiveShed shedder(kRate, 2, kTwentyFour, kStandard);
  const std::vector<std::vector<unsigned>> removed = shed(shedder, samples);
  bool shed_some = false;
  bool never_for_nothing = true;
  for (std::size_t channel = 0; channel < 2; ++channel) {
    for (std::size_t block = 0; block < removed.at(channel).size(); ++block) {
      std::uint32_t any = 0;
      bool changed = false;
      for (std::size_t index = 0; index < kBlock; ++index) {
        const std::size_t frame = (block * kBlock) + index;
        any |= static_cast<std::uint32_t>(samples.at(channel).at(frame));
        changed = changed || samples.at(channel).at(frame) != was.at(channel).at(frame);
      }
      shed_some = shed_some || removed.at(channel).at(block) > kSpare;
      never_for_nothing = never_for_nothing && (!changed || std::countr_zero(any) > static_cast<int>(kSpare));
    }
  }
  FOC_CHECK(shed_some);
  FOC_CHECK(never_for_nothing);
}

FOC_TEST(the_same_sound_is_shed_the_same_way) {
  Channels first = sound(2'000'000.0, 400'000);
  Channels second = first;
  AdaptiveShed one(kRate, 2, kTwentyFour, kStandard);
  AdaptiveShed two(kRate, 2, kTwentyFour, kStandard);
  (void)shed(one, first);
  (void)shed(two, second);
  FOC_CHECK(first == second);
}

FOC_TEST(a_shed_turned_on_starts_afresh) {
  // Off for a while, then on: the same as one made at that moment - and again after a while off.
  Channels before = sound(2'000'000.0, 400'000, 8);
  Channels after = sound(1'500'000.0, 300'000, 24);
  Channels fresh = after;
  AdaptiveShed late(kRate, 2, kTwentyFour, 0);
  FOC_CHECK(!late.on());
  (void)shed(late, before);
  FOC_CHECK(before == sound(2'000'000.0, 400'000, 8));  // off: left as it is
  late.set_level(kStandard);
  FOC_CHECK(late.on());
  (void)shed(late, after);
  AdaptiveShed made(kRate, 2, kTwentyFour, kStandard);
  (void)shed(made, fresh);
  FOC_CHECK(after == fresh);
  late.set_level(0);
  FOC_CHECK(late.removed(0) == 0);
  Channels again = sound(1'500'000.0, 300'000, 24);
  late.set_level(kStandard);
  (void)shed(late, again);
  FOC_CHECK(again == fresh);
}

// Power of `values` from `low` to `high` Hz, over the last 4096 frames (Hann).
double band_power(const std::vector<double>& values, double low, double high) {
  constexpr std::size_t kLength = 4096;
  std::vector<std::complex<double>> spectrum(kLength);
  const std::size_t start = values.size() - kLength;
  for (std::size_t index = 0; index < kLength; ++index) {
    const double window =
        0.5 -
        (0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(index) / static_cast<double>(kLength)));
    spectrum.at(index) = values.at(start + index) * window;
  }
  foc::dsp::fourier_transform(spectrum);
  double sum = 0.0;
  for (std::size_t bin = 1; bin < kLength / 2; ++bin) {
    const double frequency = static_cast<double>(bin) * kRate / static_cast<double>(kLength);
    if (frequency >= low && frequency < high) {
      sum += std::norm(spectrum.at(bin));
    }
  }
  return sum;
}

// Noise of each channel's own, darkened (two one-pole low-passes at 1 kHz: 12 dB an octave over it).
Channels rumble() {
  Channels channels(2, std::vector<std::int32_t>(kBlocks * kBlock));
  const double pole = 1.0 - std::exp(-2.0 * std::numbers::pi * 1000.0 / kRate);
  std::uint32_t state = 77;
  for (std::vector<std::int32_t>& samples : channels) {
    double first = 0.0;
    double second = 0.0;
    for (std::int32_t& sample : samples) {
      state = (state * 1664525U) + 1013904223U;
      const auto white = static_cast<double>(state >> 8U) - static_cast<double>(1U << 23U);
      first += pole * (white - first);
      second += pole * (first - second);
      sample = static_cast<std::int32_t>(std::lround(second));
    }
  }
  return channels;
}

FOC_TEST(every_build_of_the_shed_sheds_the_same) {
  // (Built for any x86 processor, for SSE4.1 and for AVX2; the processor's best is used, or the one
  // asked for: core/simd/simd.h.)
  using foc::simd::InstructionSet;
  for (const double tone : {2'000'000.0, 30'000.0}) {
    const Channels source = sound(tone, static_cast<std::int32_t>(tone / 5.0));
    Channels plain = source;
    foc::simd::request(InstructionSet::Baseline);
    AdaptiveShed one(kRate, 2, kTwentyFour, kStandard);
    const std::vector<std::vector<unsigned>> plain_removed = shed(one, plain);
    for (const InstructionSet set : {InstructionSet::Sse41, InstructionSet::Best}) {
      Channels other = source;
      foc::simd::request(set);
      AdaptiveShed two(kRate, 2, kTwentyFour, kStandard);
      const std::vector<std::vector<unsigned>> other_removed = shed(two, other);
      FOC_CHECK(plain == other);
      FOC_CHECK(plain_removed == other_removed);
    }
  }
  foc::simd::request(InstructionSet::Best);
}

FOC_TEST(the_noise_follows_the_sound) {
  // Flat, rounding noise would be as strong at 8-12 kHz as at 1-2; shaped, it follows the sound's
  // outline down, under it.
  const Channels was = rumble();
  Channels samples = was;
  AdaptiveShed shedder(kRate, 2, kTwentyFour, kStandard);
  const std::vector<std::vector<unsigned>> removed = shed(shedder, samples);
  FOC_CHECK(mean_of_last(removed.at(0), kBlocks / 2) >= 2.0);
  std::vector<double> noise(was.front().size());
  for (std::size_t frame = 0; frame < noise.size(); ++frame) {
    noise.at(frame) = static_cast<double>(samples.front().at(frame) - was.front().at(frame));
  }
  const double low = band_power(noise, 1000.0, 2000.0) / 1000.0;
  const double high = band_power(noise, 8000.0, 12000.0) / 4000.0;
  FOC_CHECK(low > 10.0 * high);  // over 10 dB
}

FOC_TEST(unshaped_the_noise_is_flat_and_the_bits_the_same) {
  // Shaping moves the noise, not the bits: the same blocks lose the same bits, and the noise lies
  // as strong at 8-12 kHz as at 1-2 (within 3 dB), not 10 dB under.
  const Channels was = rumble();
  Channels shaped = was;
  Channels flat = was;
  AdaptiveShed one(kRate, 2, kTwentyFour, kStandard);
  AdaptiveShed two(kRate, 2, kTwentyFour, kStandard, {.shaped = false});
  FOC_CHECK(shed(one, shaped) == shed(two, flat));
  std::vector<double> noise(was.front().size());
  for (std::size_t frame = 0; frame < noise.size(); ++frame) {
    noise.at(frame) = static_cast<double>(flat.front().at(frame) - was.front().at(frame));
  }
  const double low = band_power(noise, 1000.0, 2000.0) / 1000.0;
  const double high = band_power(noise, 8000.0, 12000.0) / 4000.0;
  FOC_CHECK(low < 2.0 * high && high < 2.0 * low);
}

// Two channels of noise with nothing over `top` Hz (a long windowed-sinc low-pass), as a master
// cut there: `count` blocks.
Channels dull(double top, std::size_t count = kBlocks) {
  constexpr std::size_t kTaps = 255;
  constexpr std::size_t kCentre = kTaps / 2;
  std::array<double, kTaps> taps{};
  for (std::size_t tap = 0; tap < kTaps; ++tap) {
    const double from = static_cast<double>(tap) - static_cast<double>(kCentre);
    const double cut = 2.0 * top / kRate;
    const double sinc =
        tap == kCentre ? cut : std::sin(std::numbers::pi * cut * from) / (std::numbers::pi * from);
    const double hann =
        0.5 - (0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(tap) / (kTaps - 1)));
    taps.at(tap) = sinc * hann;
  }
  Channels channels(2, std::vector<std::int32_t>(count * kBlock));
  std::uint32_t state = 99;
  for (std::vector<std::int32_t>& samples : channels) {
    std::vector<double> white(samples.size() + kTaps);
    for (double& value : white) {
      state = (state * 1664525U) + 1013904223U;
      value = static_cast<double>(state >> 8U) - static_cast<double>(1U << 23U);
    }
    for (std::size_t frame = 0; frame < samples.size(); ++frame) {
      double sum = 0.0;
      for (std::size_t tap = 0; tap < kTaps; ++tap) {
        sum += taps.at(tap) * white.at(frame + tap);
      }
      samples.at(frame) = static_cast<std::int32_t>(std::lround(sum * 0.25));
    }
  }
  return channels;
}

FOC_TEST(a_lower_top_sheds_more_of_sound_cut_under_the_usual_one) {
  // Cut at 11 kHz: from 16 kHz down the empty band holds the shed to almost nothing; from 12 kHz
  // only the music's own bands count.
  const Channels was = dull(11000.0);
  Channels high = was;
  Channels low = was;
  AdaptiveShed usual(kRate, 2, kTwentyFour, kStandard);
  AdaptiveShed lower(kRate, 2, kTwentyFour, kStandard, {.top_hz = 12000});
  const double from_usual = mean_of_last(shed(usual, high).at(0), kBlocks / 2);
  const double from_lower = mean_of_last(shed(lower, low).at(0), kBlocks / 2);
  FOC_CHECK(from_lower > from_usual + 3.0);
}

constexpr std::size_t kHold = 188;  // blocks: 2 s of 512 frames at 48 kHz (a group's wait to stop counting)
constexpr std::size_t kPastHold = 256;
constexpr std::uint32_t kLowestTop = 12000;
constexpr AdaptiveShed::Tuning kFollowing{.follows = true};

FOC_TEST(following_leaves_sound_up_to_the_top_as_it_was) {
  const Channels was = sound(2'000'000.0, 400'000, kPastHold);
  Channels plain = was;
  Channels followed = was;
  AdaptiveShed usual(kRate, 2, kTwentyFour, kStandard);
  AdaptiveShed following(kRate, 2, kTwentyFour, kStandard, kFollowing);
  std::vector<std::uint32_t> tops;
  FOC_CHECK(shed(usual, plain) == shed(following, followed, &tops));
  FOC_CHECK(plain == followed);
  FOC_CHECK(std::ranges::all_of(tops, [](std::uint32_t top) { return top == AdaptiveShed::kTopHz; }));
}

FOC_TEST(following_a_cut_brings_the_top_down_after_two_seconds_and_sheds_more) {
  // Nothing over 11 kHz: every group from 12 kHz up empty, from the first block.
  const Channels was = dull(11000.0, kPastHold);
  Channels plain = was;
  Channels followed = was;
  AdaptiveShed usual(kRate, 2, kTwentyFour, kStandard);
  AdaptiveShed following(kRate, 2, kTwentyFour, kStandard, kFollowing);
  std::vector<std::uint32_t> tops;
  const std::vector<unsigned> from_usual = shed(usual, plain).at(0);
  const std::vector<unsigned> from_following = shed(following, followed, &tops).at(0);
  FOC_CHECK(tops.at(kHold - 2) == AdaptiveShed::kTopHz);
  FOC_CHECK(tops.at(kHold + 1) == kLowestTop);
  FOC_CHECK(tops.back() == kLowestTop);
  constexpr std::size_t kLast = 32;
  FOC_CHECK(mean_of_last(from_following, kLast) > mean_of_last(from_usual, kLast) + 3.0);
}

FOC_TEST(following_goes_back_up_with_the_second_block_of_sound_over_the_cut) {
  constexpr std::size_t kCut = kHold + 12;
  Channels music = dull(11000.0, kCut);
  const Channels bright = sound(2'000'000.0, 400'000, 8);
  for (std::size_t channel = 0; channel < music.size(); ++channel) {
    music.at(channel).insert(music.at(channel).end(), bright.at(channel).begin(), bright.at(channel).end());
  }
  AdaptiveShed following(kRate, 2, kTwentyFour, kStandard, kFollowing);
  std::vector<std::uint32_t> tops;
  (void)shed(following, music, &tops);
  FOC_CHECK(tops.at(kCut) == kLowestTop);  // (one block over the cut could be a blip)
  FOC_CHECK(tops.at(kCut + 1) == AdaptiveShed::kTopHz);
}

FOC_TEST(following_lets_a_blip_over_the_cut_go_by) {
  // A click at 14 kHz every second, 64 frames centered where a block starts: over the empty mark in
  // the long analysis centered on it (ending with that block), far under it in the ones beside. Read
  // as sound, each would hold the groups around 14 kHz for 2 s, and the top over them.
  Channels music = dull(11000.0, kPastHold);
  constexpr std::size_t kEvery = 48;
  constexpr std::size_t kClick = 64;
  for (std::size_t block = kEvery; block < kPastHold; block += kEvery) {
    for (std::size_t index = 0; index < kClick; ++index) {
      const double from = static_cast<double>(index) - 32.0;
      const double envelope = 0.5 + (0.5 * std::cos(2.0 * std::numbers::pi * from / 64.0));
      const double value = 300'000.0 * envelope * std::sin(2.0 * std::numbers::pi * 14000.0 * from / kRate);
      for (std::vector<std::int32_t>& samples : music) {
        samples.at((block * kBlock) - (kClick / 2) + index) += static_cast<std::int32_t>(std::lround(value));
      }
    }
  }
  AdaptiveShed following(kRate, 2, kTwentyFour, kStandard, kFollowing);
  std::vector<std::uint32_t> tops;
  (void)shed(following, music, &tops);
  FOC_CHECK(std::ranges::all_of(std::span(tops).subspan(kHold + 1),
                                [](std::uint32_t top) { return top == kLowestTop; }));
}

FOC_TEST(the_encoder_sheds_adaptively_in_short_blocks) {
  const Channels music = sound(2'000'000.0, 400'000);
  std::vector<std::int32_t> interleaved;
  for (std::size_t frame = 0; frame < music.front().size(); ++frame) {
    interleaved.push_back(music.at(0).at(frame));
    interleaved.push_back(music.at(1).at(frame));
  }
  const auto size = [&interleaved](std::uint8_t level) {
    foc::FlacEncoder encoder(foc::FlacEncoder::Format{.sample_rate = kRate,
                                                      .channels = 2,
                                                      .bits_per_sample = kTwentyFour,
                                                      .short_blocks = true,
                                                      .shed_level = level});
    std::vector<std::byte> out;
    encoder.write(interleaved, out);
    encoder.finish(out);
    return out.size();
  };
  const std::size_t lossless = size(0);
  FOC_CHECK(size(kStandard) < lossless / 2);
  FOC_CHECK(size(7) < size(1));
  FOC_CHECK(size(8) < size(7) && size(9) < size(8) && size(10) < size(9) && size(11) < size(10));
}

}  // namespace
