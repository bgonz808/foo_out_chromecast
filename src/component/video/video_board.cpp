#include "video_board.h"

#include <SDK/foobar2000.h>

#include <format>
#include <string>
#include <utility>
#include <vector>

namespace foc {
namespace {

std::string clock_time() {
  SYSTEMTIME now{};
  GetLocalTime(&now);
  return std::format("{:02}:{:02}:{:02}", now.wHour, now.wMinute, now.wSecond);
}

}  // namespace

VideoBoard& VideoBoard::instance() {
  static VideoBoard board;
  return board;
}

void VideoBoard::publish(const VideoStatus& status) {
  const MutexLock lock(mutex_);
  std::vector<std::string> events = std::move(current_.events);
  current_ = status;
  current_.events = std::move(events);
}

void VideoBoard::add_event(std::string text) {
  const MutexLock lock(mutex_);
  current_.events.push_back(clock_time() + "  " + std::move(text));
  if (current_.events.size() > kMaxEvents) {
    current_.events.erase(current_.events.begin());
  }
}

VideoStatus VideoBoard::snapshot() const {
  const MutexLock lock(mutex_);
  return current_;
}

}  // namespace foc
