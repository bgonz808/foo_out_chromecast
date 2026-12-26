// How a stream's sound is shed, if at all - a test switch for now: to a fixed depth
// (core/sound/bit_shed.h) or by as much as its own sound hides (core/sound/adaptive_shed.h,
// which wins when both are asked for). Either way in short FLAC blocks (flac_format).
#pragma once

#include <cstdint>

namespace foc::sound {

struct Shed {
  std::uint8_t keep_bits = 0;  // 0, or bits a sample at most (BitShed)
  std::uint8_t level = 0;      // 0, or AdaptiveShed's level: 1 (the finest) to AdaptiveShed::kLevels

  [[nodiscard]] constexpr bool on() const noexcept { return keep_bits != 0 || level != 0; }
  friend constexpr bool operator==(const Shed&, const Shed&) = default;
};

}  // namespace foc::sound
