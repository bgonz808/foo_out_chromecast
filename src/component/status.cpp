#include "status.h"

#include <SDK/foobar2000.h>

#include <algorithm>
#include <format>
#include <limits>
#include <utility>

namespace foc {
namespace {

std::string clock_time() {
  SYSTEMTIME now{};
  GetLocalTime(&now);
  return std::format("{:02}:{:02}:{:02}", now.wHour, now.wMinute, now.wSecond);
}

}  // namespace

StatusBoard& StatusBoard::instance() {
  static StatusBoard board;
  return board;
}

namespace {

std::uint16_t saturate(std::uint32_t value) {
  return static_cast<std::uint16_t>(
      std::min<std::uint32_t>(value, std::numeric_limits<std::uint16_t>::max()));
}

// Appends to a per-second history, keeping only the most recent values.
void append(std::vector<std::uint16_t>& history, std::uint32_t value) {
  history.push_back(saturate(value));
  if (history.size() > StatusBoard::kTimelineSeconds) {
    history.erase(history.begin(), history.begin() + static_cast<std::ptrdiff_t>(
                                                         history.size() - StatusBoard::kTimelineSeconds));
  }
}

}  // namespace

void StatusBoard::publish(const StatusSnapshot& report) {
  const MutexLock lock(mutex_);
  std::vector<std::uint16_t> timeline = std::move(current_.timeline);
  std::vector<std::uint16_t> device_history = std::move(current_.device_history);
  std::vector<std::uint16_t> queued_history = std::move(current_.queued_history);
  std::vector<std::string> events = std::move(current_.events);
  current_ = report;
  current_.active = true;
  if (report.delay_observed) {
    append(timeline, report.last_delay_ms);
  }
  append(device_history, report.device_ms);
  append(queued_history, report.queued_ms);
  current_.timeline = std::move(timeline);
  current_.device_history = std::move(device_history);
  current_.queued_history = std::move(queued_history);
  current_.events = std::move(events);
}

void StatusBoard::add_event(std::string text) {
  const MutexLock lock(mutex_);
  current_.events.push_back(clock_time() + "  " + std::move(text));
  if (current_.events.size() > kMaxEvents) {
    current_.events.erase(current_.events.begin());
  }
}

void StatusBoard::set_inactive() {
  const MutexLock lock(mutex_);
  current_.active = false;
  current_.state = "stopped";
}

StatusSnapshot StatusBoard::snapshot() const {
  const MutexLock lock(mutex_);
  return current_;
}

}  // namespace foc
