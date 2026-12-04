// The FLAC encoder in steady state asks nothing of the heap: not block after block, and not
// when a stream ends and the next begins (a skip) - the next encoder takes the working
// memory the last one left, instead of growing its own from nothing. And what it encodes
// is the same, byte for byte, whichever memory it had.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

#include "core/diagnostics/own_heap.h"
#include "core/flac/encoder.h"
#include "testing.h"

namespace {

using foc::FlacEncoder;

constexpr std::uint32_t kRate = 48000;
constexpr std::size_t kChunkFrames = 1024;  // as the player hands sound over: a little at a time
constexpr std::size_t kFrames = FlacEncoder::kBlockSize * 8;

std::vector<std::int32_t> sound() {
  std::vector<std::int32_t> interleaved;
  interleaved.reserve(kFrames * 2);
  constexpr double kTurn = 2.0 * std::numbers::pi;
  for (std::size_t frame = 0; frame < kFrames; ++frame) {
    const double time = static_cast<double>(frame) / kRate;
    interleaved.push_back(static_cast<std::int32_t>(std::lround(9000.0 * std::sin(kTurn * 220.0 * time))));
    interleaved.push_back(static_cast<std::int32_t>(std::lround(7000.0 * std::sin(kTurn * 331.0 * time))));
  }
  return interleaved;
}

// One stream's encoding, a chunk at a time, into `out` (its room made beforehand).
void encode(const std::vector<std::int32_t>& interleaved, std::vector<std::byte>& out) {
  FlacEncoder encoder(FlacEncoder::Format{.sample_rate = kRate, .channels = 2, .bits_per_sample = 16});
  const std::span<const std::int32_t> all(interleaved);
  for (std::size_t at = 0; at < all.size(); at += kChunkFrames * 2) {
    encoder.write(all.subspan(at, std::min(kChunkFrames * 2, all.size() - at)), out);
  }
  encoder.finish(out);
}

FOC_TEST(flac_the_next_stream_asks_nothing_of_the_heap) {
  const std::vector<std::int32_t> interleaved = sound();
  std::vector<std::byte> first;
  first.reserve(interleaved.size() * sizeof(std::int32_t));
  encode(interleaved, first);  // a stream: warm, and its encoder's memory left for the next

  std::vector<std::byte> second;
  second.reserve(interleaved.size() * sizeof(std::int32_t));
  const std::uint64_t before = foc::own_heap::figures().allocations;
  encode(interleaved, second);  // the next stream (a skip): a new encoder
  FOC_CHECK_HEAP(foc::own_heap::figures().allocations - before == 0);
  FOC_CHECK(second == first);
}

}  // namespace
