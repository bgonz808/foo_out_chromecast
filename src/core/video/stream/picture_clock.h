// The clock the cast picture is made by: a position in the stream (seconds of its
// sound) that moves at a steady speed close to real time, following the sound that
// has arrived. Frame n of a stream is made when the clock passes n / rate; the hosted
// visualizer's own clock is set to the same position and speed whenever they change,
// so that what it draws and when frames are taken agree.
//
// Time comes in as plain seconds (any monotonic origin), so the rules can be tested
// without threads, devices or sleeping.
#pragma once

#include <cstdint>

#include "core/video/stream/frame_timing.h"

namespace foc::video {

class PictureClock {
 public:
  explicit PictureClock(std::uint32_t frames_per_second) noexcept;

  // A stream begins at `now`, at position 0. `follows_song`: it follows another one
  // without a break (the next song), which the device plays only once the one before
  // has ended - the picture may trail its sound further.
  void begin(double now, bool follows_song) noexcept;

  struct Step {
    std::uint64_t until = 0;   // frames may be made up to (not including) this one
    bool catching_up = false;  // far behind the sound: the clock jumped ahead
    bool retold = false;  // position or speed changed (or the stream's first sound came): tell the visualizer
    double position = 0.0;  // the clock now, in stream seconds
    double speed = 1.0;     // its speed, times real time
  };

  // At `now`, with the sound's head at `head_frames` (the frame number the sound that
  // has arrived reaches) and `made` frames made so far.
  [[nodiscard]] Step step(double now, std::uint64_t head_frames, std::uint64_t made) noexcept;

  [[nodiscard]] double position(double now) const noexcept;
  // When (in `now`'s seconds) the clock reaches `position` at its present speed; infinity
  // while it stands still. Already past: the moment it was re-anchored.
  [[nodiscard]] double when(double position) const noexcept;
  [[nodiscard]] double speed() const noexcept { return speed_; }

 private:
  void anchor(double now, double position, double speed) noexcept;

  FrameTiming timing_;
  bool follows_song_ = false;
  bool still_ = true;  // no sound yet: it stands at the start
  bool told_ = false;  // the visualizer has been told this stream's clock
  // At anchor_ (seconds) the clock was at position_, and it runs at speed_.
  double anchor_ = 0.0;
  double position_ = 0.0;
  double speed_ = 1.0;
};

// Frames on demand: the frames that may be drawn now - those whose sound has come
// whole. Frame n is drawn for the middle of its time, (n + 0.5) / rate, and the
// visualizer reads up to `reach` seconds past the time it is told (a spectrum's
// window centred there, an oscilloscope's stretch after it), so frame n needs the
// sound up to (n + 0.5) / rate + reach. With `due` frames' worth of sound come, the
// frames before the number returned have all of theirs. (Drawn at the newest sound
// instead, the built-in Oscilloscope - reading 0.46 s past its time - showed up to
// 0.24 s of its trace flat: silence for sound not yet come; measured 2026-12-03.)
[[nodiscard]] std::uint64_t frames_with_their_sound(std::uint64_t due, double reach,
                                                    std::uint32_t frames_per_second) noexcept;

}  // namespace foc::video
