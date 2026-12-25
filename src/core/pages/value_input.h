// How the preference pages' values answer a step button held down and the mouse wheel
// (component/pages/live_page.cpp): when a held button steps again, and by how many; when the wheel
// steps the value under the pointer rather than scrolling the page. Pure timing, unit tested.
#pragma once

#include <cstdint>
#include <cstdlib>

namespace foc::pages {

// A step button held down: a step at the press, then after kHoldDelayMs one every kRepeatMs; held
// longer than kFasterAfterMs, kFasterSteps at a time.
inline constexpr std::uint32_t kHoldDelayMs = 400;
inline constexpr std::uint32_t kRepeatMs = 80;
inline constexpr std::uint32_t kFasterAfterMs = 1500;
inline constexpr std::uint32_t kFasterSteps = 5;

// The steps a repeat takes `held_ms` after the press (none before the delay).
[[nodiscard]] constexpr std::uint32_t repeat_steps(std::uint64_t held_ms) noexcept {
  if (held_ms < kHoldDelayMs) {
    return 0;
  }
  return held_ms < kFasterAfterMs ? 1 : kFasterSteps;
}

// The wheel over a value steps it only once the pointer has settled there: kSettleMs without moving
// more than kStillPixels, and without the page scrolling under it - a page scrolled until a value is
// under the pointer goes on scrolling (no value changed in passing). Settled, the value keeps the wheel
// until the pointer moves on. A wheel's notch is kNotch; finer wheels and touchpads add up to one.
inline constexpr std::uint64_t kSettleMs = 500;
inline constexpr int kStillPixels = 3;
inline constexpr int kNotch = 120;  // WHEEL_DELTA

class WheelSettle {
 public:
  // The pointer at (across, down), `now_ms`: moved on, or still where it rested.
  void moved(int across, int down, std::uint64_t now_ms) noexcept {
    if (std::abs(across - x_) > kStillPixels || std::abs(down - y_) > kStillPixels) {
      x_ = across;
      y_ = down;
      since_ = now_ms;
      taken_ = false;
      turned_ = 0;
    }
  }
  // The page scrolled (by the wheel or its bar): what is under the pointer changed.
  void scrolled(std::uint64_t now_ms) noexcept {
    since_ = now_ms;
    taken_ = false;
    turned_ = 0;
  }
  // Whether the pointer has settled (the value under it shown as taking the wheel).
  [[nodiscard]] bool settled(std::uint64_t now_ms) const noexcept {
    return taken_ || now_ms - since_ >= kSettleMs;
  }
  // The wheel turned by `delta` (WHEEL_DELTA a notch) over a value: the steps the value takes (up: +),
  // or nothing - with `taken` false: the page's to scroll.
  struct Turn {
    bool taken = false;
    int steps = 0;
  };
  [[nodiscard]] Turn turn(int delta, std::uint64_t now_ms) noexcept {
    if (!settled(now_ms)) {
      return Turn{};
    }
    taken_ = true;
    turned_ += delta;
    const int steps = turned_ / kNotch;
    turned_ -= steps * kNotch;
    return Turn{.taken = true, .steps = steps};
  }

 private:
  int x_ = -1;
  int y_ = -1;
  std::uint64_t since_ = 0;
  bool taken_ = false;
  int turned_ = 0;  // turned since the last step, less than a notch
};

}  // namespace foc::pages
