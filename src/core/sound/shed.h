// How a stream's sound is shed (audio rate shedding), if at all: to a fixed depth
// (core/sound/bit_shed.h, a test switch) or by as much as its own sound hides
// (core/sound/adaptive_shed.h, which wins when both are asked for). Either way in short FLAC
// blocks (flac_format), or with variable_blocks short only while it sheds.
#pragma once

#include <cstdint>

#include "core/sound/adaptive_shed.h"

namespace foc::sound {

struct Shed {
  std::uint8_t keep_bits = 0;  // 0, or bits a sample at most (BitShed)
  std::uint8_t level = 0;      // 0, or AdaptiveShed's level: 1 (the finest) to AdaptiveShed::kLevels
  // Frames numbered by their first sample, so that the block size may change within the stream: long
  // blocks while nothing is shed, short ones while the sound is (FlacEncoder::Format::variable_blocks).
  bool variable_blocks = false;
  // A test switch (with variable_blocks): the adaptive shed off, then on, in turns of this many frames.
  std::uint32_t shed_every = 0;
  AdaptiveShed::Tuning tuning{};  // the adaptive shed's top and shaping
  // A test switch: the first frame's sample number (FlacEncoder::Format).
  std::uint64_t first_sample = 0;
  // A test switch: the level stepped from 0 up to `level` and back down, a step every this many frames.
  std::uint32_t step_every = 0;

  [[nodiscard]] constexpr bool on() const noexcept { return keep_bits != 0 || level != 0; }
  friend constexpr bool operator==(const Shed&, const Shed&) = default;
};

}  // namespace foc::sound
