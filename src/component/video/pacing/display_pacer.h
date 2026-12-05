// Paces a window's pictures to the display: a thread of its own waits, on a precise
// timer, until just after the display's refresh (vblank) on which a picture is due, and
// posts the window a message to paint then. A picture painted then is shown at the next
// refresh, and every one stays up for the same number of refreshes - steady, where a
// window timer (whole system ticks of 15.6 ms) makes 33 ms into 31 and 47 by turns.
// Nothing on the window's own thread waits for the display.
#pragma once

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <thread>

#include "core/attributes.h"

namespace foc {

class DisplayPacer {
 public:
  using Clock = std::chrono::steady_clock;

  // Posts `message` to `window` for each picture, `pictures_per_second` at most (a
  // whole number of refreshes apart).
  DisplayPacer(HWND window FOC_LIFETIMEBOUND, UINT message, int pictures_per_second);
  // Sets `event` for each picture instead (a thread of its own waits for it).
  DisplayPacer(HANDLE event FOC_LIFETIMEBOUND, int pictures_per_second);
  ~DisplayPacer();
  DisplayPacer(const DisplayPacer&) = delete;
  DisplayPacer& operator=(const DisplayPacer&) = delete;
  DisplayPacer(DisplayPacer&&) = delete;
  DisplayPacer& operator=(DisplayPacer&&) = delete;

  // Fewer pictures while nothing moves (0: none until set again). Any thread.
  void set_rate(int pictures_per_second) noexcept;
  // When the picture after the one last posted will be painted (for whoever must have
  // it ready by then). Any thread.
  [[nodiscard]] Clock::time_point following() const noexcept {
    return Clock::time_point(Clock::duration(following_.load()));
  }

 private:
  void begin();  // (the constructors') its events and timer made, its thread started
  void run();

  HWND window_ = nullptr;
  UINT message_ = 0;
  HANDLE event_ = nullptr;  // set instead of the message, if not null
  std::atomic<int> rate_;
  std::atomic<Clock::rep> following_{0};
  HANDLE stop_ = nullptr;     // set once: the thread ends
  HANDLE changed_ = nullptr;  // the rate changed
  HANDLE timer_ = nullptr;    // precise
  std::thread thread_;
};

}  // namespace foc
