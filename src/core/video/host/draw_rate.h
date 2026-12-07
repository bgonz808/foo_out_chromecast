// An even FPS for a visualizer slower than the cast's rate (the user, 2026-12-07: under Prefer
// Resolution "do we try the FPS reduction? Or is that a by-product of slow anyways?"). Left to
// itself, a slow visualizer's frames are held as they come - an uneven 37-45 a second, which
// judders more than a steady 30. Here: the smallest step - 1 frame in s new (30, 20, 15 of 60) -
// whose time its drawing fits with room, after a few seconds slower in a row (the gentlest step
// they all needed); a step back up only after its drawing has fitted the step below for a calm.
// Where it may not step (the encoder the slower stage, for one: on one graphics card the two
// trade places second by second) the step is held, not dropped - and still released by a calm:
// never a standing hold.
//
// Only where the size cannot give way instead (the pipeline says): Prefer Resolution, the
// smallest size already, a pegged Render - and only while its drawing, not the encoder, is the
// slower stage (the encoder's own steps are the stride's).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace foc::video {

class DrawRate {
 public:
  static constexpr std::uint32_t kMostStep = 4;  // 15 a second of 60
  static constexpr double kRoom = 1.1;           // its drawing at most this share... of the step's time, inverted
  static constexpr std::uint32_t kCalmSeconds = 10;
  static constexpr std::uint32_t kBehindSeconds = 3;

  // Once a second: its mean drawing time and the frame's time (µs; 0: nothing drawn), and
  // whether a slower step may be taken now. The step now.
  std::uint32_t second(double draw_us, double frame_us, bool may) noexcept {
    if (draw_us <= 0.0 || frame_us <= 0.0) {
      return step_;
    }
    const auto needed = static_cast<std::uint32_t>(std::ceil((draw_us * kRoom) / frame_us));
    const std::uint32_t fits = std::clamp(needed, 1U, kMostStep);
    if (fits > step_ && may) {
      calm_ = 0;
      gentlest_ = behind_ == 0 ? fits : std::min(gentlest_, fits);
      if (++behind_ >= kBehindSeconds) {
        step_ = gentlest_;  // slower for a few seconds: the step they all needed
        behind_ = 0;
      }
      return step_;
    }
    behind_ = 0;
    if (fits < step_) {
      if (++calm_ >= kCalmSeconds) {
        --step_;  // fitted the step below for a calm: one step back up
        calm_ = 0;
      }
    } else {
      calm_ = 0;
    }
    return step_;
  }

  [[nodiscard]] std::uint32_t step() const noexcept { return step_; }

 private:
  std::uint32_t step_ = 1;
  std::uint32_t calm_ = 0;
  std::uint32_t behind_ = 0;
  std::uint32_t gentlest_ = 1;  // the smallest step the seconds behind needed
};

}  // namespace foc::video
