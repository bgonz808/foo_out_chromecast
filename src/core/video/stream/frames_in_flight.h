// Pictures given to the encoder whose frames have not come out yet. The encoder
// numbers nothing of ours: its frames come out in the order the pictures went in, so
// the oldest picture still waiting says which stream and which frame of it each
// encoded frame is. A frame for a stream that has ended since is recognized as such.
#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>

namespace foc::video {

class FramesInFlight {
 public:
  struct Picture {
    std::uint64_t stream = 0;                        // 0: no stream (a picture encoded for its own sake)
    std::uint64_t number = 0;                        // its frame number in that stream
    std::chrono::steady_clock::time_point finished;  // the visualizer finished it (none: not new)
  };

  // A picture went into the encoder.
  void given(std::uint64_t stream, std::uint64_t number,
             std::chrono::steady_clock::time_point finished = {}) {
    waiting_.push_back({.stream = stream, .number = number, .finished = finished});
  }

  // An encoded frame came out: the picture it is. Empty if none was waiting (an
  // encoder that made a frame of its own: not ours to place).
  [[nodiscard]] std::optional<Picture> came_out() {
    if (waiting_.empty()) {
      return std::nullopt;
    }
    const Picture oldest = waiting_.front();
    waiting_.pop_front();
    return oldest;
  }

  // How far `stream`'s frames are decided, `made` of them having been made: up to its
  // oldest picture still inside the encoder, else all of them.
  [[nodiscard]] std::uint64_t decided(std::uint64_t stream, std::uint64_t made) const {
    for (const Picture& waiting : waiting_) {
      if (waiting.stream == stream) {
        return waiting.number < made ? waiting.number : made;
      }
    }
    return made;
  }

  [[nodiscard]] std::size_t size() const noexcept { return waiting_.size(); }

 private:
  std::deque<Picture> waiting_;
};

}  // namespace foc::video
