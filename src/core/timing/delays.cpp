#include "delays.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>

namespace foc::delays {
namespace {

using std::chrono::milliseconds;
using std::chrono::minutes;
using std::chrono::seconds;

constexpr std::array<About, kDelays> kAbout{{
    {.key = "picture_rest",
     .name = "Picture, no stream",
     .words = "output open, no stream: let go after this",
     .usual = seconds(15),
     .least = seconds(1),
     .most = minutes(5)},
    {.key = "picture_after_output",
     .name = "Picture after a stop",
     .words = "kept for the next start; none: let go with the stop",
     .usual = seconds(0),
     .least = seconds(0),
     .most = minutes(5)},
    {.key = "visualizer_quiet",
     .name = "Visualizer idles",
     .words = "no sound: the visualizer idles after this",
     .usual = seconds(3),
     .least = milliseconds(500),
     .most = minutes(1)},
    {.key = "session_after_output",
     .name = "Session after a stop",
     .words = "device session kept for the next start; none: closed",
     .usual = seconds(30),
     .least = seconds(0),
     .most = minutes(5)},
    {.key = "card_device",
     .name = "Card device",
     .words = "after the last captured picture: let go after this",
     .usual = seconds(30),
     .least = seconds(1),
     .most = minutes(5)},
    {.key = "covers",
     .name = "Covers",
     .words = "a cover not asked for: let go after this",
     .usual = seconds(30),
     .least = seconds(1),
     .most = minutes(5)},
}};

constexpr std::array<milliseconds, 12> kSteps{milliseconds(0), milliseconds(500), seconds(1),  seconds(2),
                                              seconds(3),      seconds(5),        seconds(10), seconds(15),
                                              seconds(30),     minutes(1),        minutes(2),  minutes(5)};

std::array<std::atomic<std::int64_t>, kDelays>& values() noexcept {
  static std::array<std::atomic<std::int64_t>, kDelays> all{kAbout[0].usual.count(), kAbout[1].usual.count(),
                                                            kAbout[2].usual.count(), kAbout[3].usual.count(),
                                                            kAbout[4].usual.count(), kAbout[5].usual.count()};
  return all;
}

}  // namespace

const About& about(Delay delay) noexcept {
  return kAbout.at(static_cast<std::size_t>(delay));
}

std::string setting_name(Delay delay) {
  return std::format("foo_out_chromecast.delay.{}_ms", about(delay).key);
}

milliseconds get(Delay delay) noexcept {
  return milliseconds(values().at(static_cast<std::size_t>(delay)).load(std::memory_order_relaxed));
}

milliseconds set(Delay delay, milliseconds value) noexcept {
  const About& its = about(delay);
  const milliseconds within = std::clamp(value, its.least, its.most);
  values().at(static_cast<std::size_t>(delay)).store(within.count(), std::memory_order_relaxed);
  return within;
}

milliseconds stepped(Delay delay, milliseconds value, int direction) noexcept {
  const About& its = about(delay);
  milliseconds next = value;
  if (direction > 0) {
    const auto above = std::ranges::upper_bound(kSteps, value);
    next = above == kSteps.end() ? kSteps.back() : *above;
  } else if (direction < 0) {
    const auto at = std::ranges::lower_bound(kSteps, value);
    next = at == kSteps.begin() ? kSteps.front() : *(at - 1);
  }
  return std::clamp(next, its.least, its.most);
}

std::string text(milliseconds value) {
  constexpr std::int64_t kMsPerSecond = 1000;
  constexpr std::int64_t kMsPerMinute = 60'000;
  const std::int64_t ms = value.count();
  if (ms == 0) {
    return "none";
  }
  if (ms >= kMsPerMinute && ms % kMsPerMinute == 0) {
    return std::format("{} min", ms / kMsPerMinute);
  }
  if (ms % kMsPerSecond == 0) {
    return std::format("{} s", ms / kMsPerSecond);
  }
  return std::format("{:.1f} s", static_cast<double>(ms) / static_cast<double>(kMsPerSecond));
}

}  // namespace foc::delays
