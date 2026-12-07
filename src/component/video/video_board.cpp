#include "video_board.h"

#include <SDK/foobar2000.h>

#include <atomic>
#include <chrono>
#include <cstdint>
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
  version_.fetch_add(1, std::memory_order_relaxed);
}

void VideoBoard::looked() const noexcept {
  looked_at_ms_.store(GetTickCount64(), std::memory_order_relaxed);
}

bool VideoBoard::watched() const noexcept {
  // Three of a page's once-a-second asks may go missing before it counts as closed.
  constexpr std::uint64_t kStillLookingMs = 3500;
  const std::uint64_t at = looked_at_ms_.load(std::memory_order_relaxed);
  return at != 0 && GetTickCount64() - at <= kStillLookingMs;
}

void VideoBoard::publish_live(const video::VisualizerSummary& summary) {
  {
    const MutexLock lock(mutex_);
    live_ = summary;
  }
  live_version_.fetch_add(1, std::memory_order_relaxed);
}

void VideoBoard::live(video::VisualizerSummary& into) const {
  live_read_ms_.store(GetTickCount64(), std::memory_order_relaxed);
  const MutexLock lock(mutex_);
  into = live_;
}

std::uint64_t VideoBoard::live_version() const noexcept {
  live_read_ms_.store(GetTickCount64(), std::memory_order_relaxed);
  return live_version_.load(std::memory_order_relaxed);
}

bool VideoBoard::live_wanted() const noexcept {
  constexpr std::uint64_t kStillReadingMs = 1000;
  const std::uint64_t at = live_read_ms_.load(std::memory_order_relaxed);
  return at != 0 && GetTickCount64() - at <= kStillReadingMs;
}

std::uint64_t VideoBoard::version() const noexcept {
  looked();
  return version_.load(std::memory_order_relaxed);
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
  version_.fetch_add(1, std::memory_order_relaxed);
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
  looked();
  const MutexLock lock(mutex_);
  return current_;
}

void VideoBoard::snapshot(VideoStatus& into) const {
  looked();
  const MutexLock lock(mutex_);
  into = current_;
}

}  // namespace foc
