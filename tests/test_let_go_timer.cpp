// The wait before letting go: it calls once after the wait; armed again, the wait starts over;
// cancelled or stopped, it does not call; stop() returns with no call running.
#include <atomic>
#include <chrono>
#include <thread>

#include "core/timing/let_go_timer.h"
#include "testing.h"

namespace {

using foc::LetGoTimer;
using std::chrono::milliseconds;

// Waits up to `most` for `calls` to reach `wanted` (the system may serve the timer late).
bool reaches(const std::atomic<int>& calls, int wanted, milliseconds most) {
  const auto until = std::chrono::steady_clock::now() + most;
  while (calls.load() < wanted && std::chrono::steady_clock::now() < until) {
    std::this_thread::sleep_for(milliseconds(10));
  }
  return calls.load() >= wanted;
}

FOC_TEST(let_go_timer_calls_once_after_the_wait) {
  std::atomic<int> calls{0};
  LetGoTimer timer([&calls] { ++calls; });
  timer.arm(milliseconds(20));
  FOC_CHECK(reaches(calls, 1, milliseconds(3000)));
  std::this_thread::sleep_for(milliseconds(100));
  FOC_CHECK(calls.load() == 1);  // once
}

FOC_TEST(let_go_timer_armed_again_starts_over) {
  std::atomic<int> calls{0};
  LetGoTimer timer([&calls] { ++calls; });
  timer.arm(milliseconds(2000));
  timer.arm(milliseconds(20));  // the newer wait replaces the older
  FOC_CHECK(reaches(calls, 1, milliseconds(1500)));
}

FOC_TEST(let_go_timer_cancelled_or_stopped_does_not_call) {
  std::atomic<int> calls{0};
  {
    LetGoTimer timer([&calls] { ++calls; });
    timer.arm(milliseconds(50));
    timer.cancel();
    std::this_thread::sleep_for(milliseconds(1300));  // (past the system's window too)
    FOC_CHECK(calls.load() == 0);
    timer.arm(milliseconds(50));
    timer.stop();
    timer.arm(milliseconds(10));  // nothing after stop()
  }
  std::this_thread::sleep_for(milliseconds(1300));
  FOC_CHECK(calls.load() == 0);
}

}  // namespace
