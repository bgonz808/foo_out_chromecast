#include "moved_bytes.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace foc::moved {
namespace {

// Constant-initialised: a copy may be counted before any constructor of ours has run.
std::array<std::atomic<std::uint64_t>, kStages>& counters() noexcept {
  constinit static std::array<std::atomic<std::uint64_t>, kStages> kept{};
  return kept;
}

}  // namespace

void add(Stage stage, std::size_t bytes) noexcept {
  counters().at(static_cast<std::size_t>(stage)).fetch_add(bytes, std::memory_order_relaxed);
}

std::array<std::uint64_t, kStages> totals() noexcept {
  std::array<std::uint64_t, kStages> out{};
  for (std::size_t index = 0; index < kStages; ++index) {
    out.at(index) = counters().at(index).load(std::memory_order_relaxed);
  }
  return out;
}

std::string_view name(Stage stage) noexcept {
  switch (stage) {
    case Stage::SoundIn:
      return "sound in";
    case Stage::SoundKept:
      return "sound kept";
    case Stage::SoundRead:
      return "sound read";
    case Stage::PictureCopy:
      return "picture copies";
    case Stage::CanvasUpload:
      return "canvas to card";
    case Stage::Convert:
      return "conversion";
    case Stage::FrameRing:
      return "frame ring";
    case Stage::Fragment:
      return "fragments";
    case Stage::Sent:
      return "sent";
  }
  return "?";
}

}  // namespace foc::moved
