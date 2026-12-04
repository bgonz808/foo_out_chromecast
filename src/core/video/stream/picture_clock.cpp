#include "picture_clock.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace foc::video {
namespace {

// The output is given its sound in bursts (a quarter of a second at a time, say), so
// the sound's head moves in steps. Frames are made at a steady pace instead, this far
// behind the head: far enough that the next burst has always arrived.
constexpr double kHoldBackSeconds = 0.5;

// How the clock follows the sound, by kind of stream.
struct Following {
  double comfort;   // up to this far behind the arrived sound, exactly real time
  double catch_up;  // further behind than this, it jumps
  double fastest;   // in between, at most this much faster than real time
};
// The first stream of a cast (or after a skip): the device plays almost as soon as data
// arrives, so the picture gets close behind the sound quickly - by running fast (up to
// 4 times real time), never by jumping: a jump holds one picture over the slots it
// passes, which made the first seconds a slideshow (one picture a second, measured).
// Running fast, every frame shows the visualizer at its own moment.
constexpr Following kStarting{.comfort = 0.5, .catch_up = 1.0e9, .fastest = 1.5};
// How strongly a cold start's pace is pulled: 1 s behind already means 2x real time.
constexpr double kStartingPull = 1.0;
// A stream that follows another (the next song): its sound arrives in a burst, but
// the device plays it only once the song before has ended, seconds later. So the
// picture may trail the burst; no jumping, no running fast; 2% faster is not visible.
constexpr Following kFollowing{.comfort = 3.0, .catch_up = 6.0, .fastest = 1.02};
// How strongly the pace is pulled back into range.
constexpr double kPull = 0.1;
constexpr double kSlowest = 0.9;
constexpr double kSpeedStep = 0.005;  // smaller changes are not worth a new anchor

}  // namespace

PictureClock::PictureClock(std::uint32_t frames_per_second) noexcept
    : rate_(static_cast<double>(std::max<std::uint32_t>(frames_per_second, 1))) {}

void PictureClock::begin(double now, bool follows_song) noexcept {
  follows_song_ = follows_song;
  told_ = false;
  still_ = true;
  anchor_ = now;
  position_ = 0.0;
  speed_ = 1.0;
}

double PictureClock::when(double position) const noexcept {
  if (still_ || speed_ <= 0.0) {
    return std::numeric_limits<double>::infinity();
  }
  return anchor_ + (std::max(position - position_, 0.0) / speed_);
}

double PictureClock::position(double now) const noexcept {
  return position_ + ((now - anchor_) * speed_);
}

void PictureClock::anchor(double now, double position, double speed) noexcept {
  anchor_ = now;
  position_ = position;
  speed_ = speed;
}

PictureClock::Step PictureClock::step(double now, std::uint64_t head_frames, std::uint64_t made) noexcept {
  const double head = static_cast<double>(head_frames) / rate_;
  double at = position(now);
  Step result;
  if (head_frames == 0) {
    // No sound yet: the clock stands still at the start, and so does the visualizer's
    // (stopped there when the stream began). Retold, it would start running ahead of
    // sound it does not have.
    anchor(now, 0.0, speed_);
    still_ = true;
    result.position = 0.0;
    result.speed = 0.0;
    return result;
  }
  still_ = false;
  if (at > head) {
    // Never ahead of the sound that has arrived (before a stream's first sound, it
    // waits at the start): the visualizer, asked for a moment without its sound,
    // draws the same empty picture (measured: no new picture for the first 5 s).
    const bool moved = at - head > 1.0 / rate_;
    at = head;
    anchor(now, at, speed_);
    result.retold = moved;
  }
  const double behind = head - at;
  const Following& follow = follows_song_ ? kFollowing : kStarting;
  result.catching_up = behind > follow.catch_up;
  if (result.catching_up) {
    at = head - kHoldBackSeconds;
    anchor(now, at, 1.0);
    result.retold = true;
  } else {
    double speed = 1.0;
    if (behind < kHoldBackSeconds) {
      speed = std::clamp(1.0 + (kPull * (behind - kHoldBackSeconds)), kSlowest, 1.0);
    } else if (behind > follow.comfort) {
      const double pull = follows_song_ ? kPull : kStartingPull;
      speed = std::clamp(1.0 + (pull * (behind - follow.comfort)), 1.0, follow.fastest);
    }
    if (std::abs(speed - speed_) >= kSpeedStep) {
      anchor(now, at, speed);
      result.retold = true;
    }
  }
  const auto reached = static_cast<std::uint64_t>(std::max(at, 0.0) * rate_);
  result.until = std::min(head_frames, std::max(reached, made));
  // Once the stream's first sound has come, the visualizer is told the clock at least
  // once (its own clock stands still at the start until then).
  if (!told_ && head_frames > 0) {
    told_ = true;
    result.retold = true;
  }
  result.position = at;
  result.speed = speed_;
  return result;
}

std::uint64_t frames_with_their_sound(std::uint64_t due, double reach,
                                      std::uint32_t frames_per_second) noexcept {
  constexpr double kMiddle = 0.5;
  constexpr double kRounding = 1e-9;  // (a frame whose reach ends exactly at the sound's end has it all)
  // The newest frame n with (n + 0.5) / rate + reach <= due / rate.
  const double newest = static_cast<double>(due) - kMiddle - (std::max(reach, 0.0) * frames_per_second);
  return newest < 0.0 ? 0 : static_cast<std::uint64_t>(std::floor(newest + kRounding)) + 1;
}

}  // namespace foc::video
