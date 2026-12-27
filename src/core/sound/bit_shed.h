// Sound shedding at a fixed depth: each block's samples kept to at most `keep` bits, rounded with
// TPDF dither (the difference of two uniform values, at most a step of the kept depth either way:
// the error then has no part that follows the sound, only its level - 6 dB a bit). The bits below
// are then zero throughout the block, and FLAC leaves them out (wasted bits): 24-bit music measured
// 2026-12-25 at 1921-2000 kbit/s lossless came to 1173-1239 at 16 bits, 599-690 at 10, 425-516 at 8
// (88-92, 52-56 and 40-44 dB from the original).
//
// A block with no more bits than that already - 16-bit sound in a 24-bit stream, silence - is left
// as it is: dither there only adds noise, and bytes (16-bit sound dithered at 18 bits came to 1448
// kbit/s, up from 1095).
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace foc::sound {

class BitShed {
 public:
  static constexpr unsigned kLeastKept = 4;

  // For a stream of `bits_per_sample` (16 or 24): `keep` bits a sample at most (kLeastKept or
  // more); 0, or as many as the stream has, sheds nothing.
  BitShed(unsigned bits_per_sample, unsigned keep) noexcept;

  [[nodiscard]] bool on() const noexcept { return shift_ != 0; }
  [[nodiscard]] unsigned keep() const noexcept { return bits_ - shift_; }

  // One block, in place: the first `frames` samples of each channel (sign-extended to 32 bits).
  // Returns whether it shed the block (not when its bits were zero already).
  bool apply(std::span<std::vector<std::int32_t>> channels, std::size_t frames) noexcept;
  // The low bits zero in all the channels' last block before it was shed (all of them for
  // silence): its depth guard's measure, for a tally.
  [[nodiscard]] unsigned zero_before() const noexcept { return zero_before_; }

 private:
  [[nodiscard]] std::uint64_t next() noexcept;

  std::uint64_t state_;  // of the dither's random numbers (splitmix64): the same from every start
  unsigned bits_;
  unsigned shift_;  // the low bits that go
  unsigned zero_before_ = 0;
};

}  // namespace foc::sound
