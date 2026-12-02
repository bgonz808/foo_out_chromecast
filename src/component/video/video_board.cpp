#include "video_board.h"

#include <SDK/foobar2000.h>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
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
  // Made when first asked for, not kept in the DLL: as a static object it was 167 KB of
  // each DLL's file (every timing's kept values, as they start out - mostly noughts; a
  // tenth of the file, binary-size-2026-12-01.txt).
  static const std::unique_ptr<VideoBoard> board(new VideoBoard());  // (its constructor is its own)
  return *board;
}

void VideoBoard::publish(const VideoStatus& status) {
  const MutexLock lock(mutex_);
  std::vector<std::string> events = std::move(current_.events);
  current_ = status;
  current_.events = std::move(events);
}

void VideoBoard::add_to_file(std::string_view text) {
  const MutexLock lock(mutex_);
  write_to_file(text);
}

void VideoBoard::write_to_file(std::string_view text) {
  if (event_file_.empty()) {
    return;
  }
  static const auto began = std::chrono::steady_clock::now();
  const auto ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
  std::ofstream(std::filesystem::path(event_file_), std::ios::app) << ms << "  " << text << '\n';
}

void VideoBoard::add_event(std::string text) {
  const MutexLock lock(mutex_);
  write_to_file(text);
  current_.events.push_back(clock_time() + "  " + std::move(text));
  if (current_.events.size() > kMaxEvents) {
    current_.events.erase(current_.events.begin());
  }
}

void VideoBoard::set_event_file(std::wstring path) {
  const MutexLock lock(mutex_);
  event_file_ = std::move(path);
}

VideoStatus VideoBoard::snapshot() const {
  const MutexLock lock(mutex_);
  return current_;
}

}  // namespace foc
