// The picture's timing: what follows from its frame rate, kept in one place so that no
// stage works it out its own way, or assumes a rate. Frame n of a stream is on screen
// for [n, n + 1) / rate of the stream's time (its sound's time) and is drawn for the
// middle of that.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace foc::video {

class FrameTiming {
 public:
  constexpr explicit FrameTiming(std::uint32_t frames_per_second) noexcept
      : rate_(std::max<std::uint32_t>(frames_per_second, 1)) {}

  [[nodiscard]] constexpr std::uint32_t frames_per_second() const noexcept { return rate_; }

  // One frame's time on screen: in seconds; as a duration, to the microsecond below.
  [[nodiscard]] constexpr double frame_seconds() const noexcept { return 1.0 / static_cast<double>(rate_); }
  [[nodiscard]] constexpr std::chrono::microseconds frame_duration() const noexcept {
    return std::chrono::microseconds(std::chrono::seconds(1)) / rate_;
  }

  // The time `frames` frames take, so also where frame number `frames` begins: in
  // seconds; in whole milliseconds, rounded down.
  [[nodiscard]] constexpr double seconds_of(std::uint64_t frames) const noexcept {
    return static_cast<double>(frames) / static_cast<double>(rate_);
  }
  [[nodiscard]] constexpr std::uint64_t milliseconds_of(std::uint64_t frames) const noexcept {
    constexpr std::uint64_t kMillisecondsPerSecond = 1000;
    return (frames * kMillisecondsPerSecond) / rate_;
  }
  // The middle of frame `frame`'s time: the moment it is drawn for.
  [[nodiscard]] constexpr double middle_of(std::uint64_t frame) const noexcept {
    constexpr double kMiddle = 0.5;
    return (static_cast<double>(frame) + kMiddle) / static_cast<double>(rate_);
  }

  // The frames in `seconds` whole seconds.
  [[nodiscard]] constexpr std::uint64_t frames_in(std::uint64_t seconds) const noexcept {
    return seconds * rate_;
  }

  // The frames whose time is over by `seconds` into the stream (none before it starts).
  [[nodiscard]] constexpr std::uint64_t frames_over_by(double seconds) const noexcept {
    return static_cast<std::uint64_t>(std::max(seconds, 0.0) * static_cast<double>(rate_));
  }
  // The same by `samples` frames of sound at `sample_rate` - exactly, in whole numbers.
  // Without a rate, none.
  [[nodiscard]] constexpr std::uint64_t frames_over_by(std::uint64_t samples,
                                                       std::uint32_t sample_rate) const noexcept {
    return sample_rate == 0 ? 0 : (samples * rate_) / sample_rate;
  }
  // The first frame that begins at or after `samples` frames of sound at `sample_rate`.
  // Without a rate, the first.
  [[nodiscard]] constexpr std::uint64_t first_frame_at(std::uint64_t samples,
                                                       std::uint32_t sample_rate) const noexcept {
    return sample_rate == 0 ? 0 : ((samples * rate_) + sample_rate - 1) / sample_rate;
  }

 private:
  std::uint32_t rate_;
};

}  // namespace foc::video
