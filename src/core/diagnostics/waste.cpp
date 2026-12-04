#include "waste.h"

#include <cstdint>

#include "core/video/stream/frame_timing.h"

namespace foc::waste {

double picture_unplayed_seconds(std::uint64_t made, std::uint64_t played, std::uint32_t sample_rate,
                                std::uint32_t frames_per_second) noexcept {
  const video::FrameTiming timing(frames_per_second);
  const std::uint64_t first = timing.first_frame_at(played, sample_rate);
  return made > first ? timing.seconds_of(made - first) : 0.0;
}

}  // namespace foc::waste
