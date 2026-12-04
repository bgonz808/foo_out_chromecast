#include "stream_log.h"

#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <span>
#include <system_error>
#include <utility>

namespace foc {
namespace {

// The time, as UTC to the second, at the front of a line.
void stamp(std::string& line) {
  const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
  std::format_to(std::back_inserter(line), "{:%FT%TZ}", now);
}

}  // namespace

StreamLog::StreamLog(std::filesystem::path file, std::uintmax_t most_bytes)
    : file_(std::move(file)), most_bytes_(most_bytes) {}

void StreamLog::drop(double sound_seconds, double picture_seconds, std::uint32_t lead_ms,
                     std::uint32_t device_ms) noexcept {
  const MutexLock lock(mutex_);
  try {
    line_.clear();
    stamp(line_);
    std::format_to(std::back_inserter(line_), ",drop,{:.2f},{:.2f},{},{}\n", sound_seconds, picture_seconds,
                   lead_ms, device_ms);
    write();
  } catch (const std::exception&) {  // NOLINT(bugprone-empty-catch): a note only; the cast goes on without it
  }
}

void StreamLog::minute(std::uint32_t lead_ms, std::uint32_t device_ms, std::uint32_t queued_ms,
                       std::span<const std::int32_t> delays_ms) noexcept {
  const MutexLock lock(mutex_);
  try {
    line_.clear();
    stamp(line_);
    std::format_to(std::back_inserter(line_), ",minute,{},{},{}", lead_ms, device_ms, queued_ms);
    for (const std::int32_t delay : delays_ms) {
      std::format_to(std::back_inserter(line_), ",{}", delay);
    }
    line_.push_back('\n');
    write();
  } catch (const std::exception&) {  // NOLINT(bugprone-empty-catch): a note only; the cast goes on without it
  }
}

void StreamLog::write() noexcept {
  try {
    std::streamoff size = 0;
    if (const std::ifstream existing(file_, std::ios::ate); existing) {
      size = existing.rdbuf()->pubseekoff(0, std::ios::cur, std::ios::in);
    }
    if (size > 0 && static_cast<std::uintmax_t>(size) + line_.size() > most_bytes_) {
      std::filesystem::path old = file_;
      old += ".old";
      std::error_code error;
      std::filesystem::rename(file_, old, error);  // (replaces the one before)
      if (error) {
        std::ofstream(file_, std::ios::trunc).close();  // (not kept: starts again all the same)
      }
    }
    std::ofstream(file_, std::ios::app) << line_;
  } catch (const std::exception&) {  // NOLINT(bugprone-empty-catch): a note only; the cast goes on without it
  }
}

}  // namespace foc
