#include "sync.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <string>

namespace foc {
namespace {

struct Waited {
  std::atomic<std::uint64_t> times{0};
  std::atomic<std::uint64_t> total_us{0};
  std::atomic<std::uint32_t> longest_us{0};
  std::array<std::atomic<std::uint64_t>, kLockWaitLimitsUs.size() + 1> by_length{};
};

Waited& waited() noexcept {
  static Waited all;
  return all;
}

}  // namespace

void detail::lock_waited(std::chrono::steady_clock::duration time) noexcept {
  const auto micros = static_cast<std::uint32_t>(std::clamp<std::chrono::microseconds::rep>(
      std::chrono::duration_cast<std::chrono::microseconds>(time).count(), 0,
      std::numeric_limits<std::uint32_t>::max()));
  Waited& all = waited();
  all.times.fetch_add(1, std::memory_order_relaxed);
  all.total_us.fetch_add(micros, std::memory_order_relaxed);
  std::size_t bucket = 0;
  while (bucket < kLockWaitLimitsUs.size() && micros > kLockWaitLimitsUs.at(bucket)) {
    ++bucket;
  }
  all.by_length.at(bucket).fetch_add(1, std::memory_order_relaxed);
  std::uint32_t longest = all.longest_us.load(std::memory_order_relaxed);
  while (micros > longest && !all.longest_us.compare_exchange_weak(longest, micros, std::memory_order_relaxed)) {
  }
}

LockWaits lock_waits() noexcept {
  const Waited& all = waited();
  LockWaits now{.times = all.times.load(std::memory_order_relaxed),
                .total_us = all.total_us.load(std::memory_order_relaxed),
                .longest_us = all.longest_us.load(std::memory_order_relaxed),
                .by_length = {}};
  for (std::size_t bucket = 0; bucket < now.by_length.size(); ++bucket) {
    now.by_length.at(bucket) = all.by_length.at(bucket).load(std::memory_order_relaxed);
  }
  return now;
}

std::string lock_waits_text() {
  constexpr double kMicrosPerMilli = 1000.0;
  const LockWaits waits = lock_waits();
  std::string text = std::format("{} times, {:.1f} ms in all, longest {:.2f} ms", waits.times,
                                 static_cast<double>(waits.total_us) / kMicrosPerMilli,
                                 waits.longest_us / kMicrosPerMilli);
  for (std::size_t bucket = 0; bucket < waits.by_length.size(); ++bucket) {
    if (waits.by_length.at(bucket) == 0) {
      continue;
    }
    const bool last = bucket == kLockWaitLimitsUs.size();
    const std::uint32_t limit = kLockWaitLimitsUs.at(last ? bucket - 1 : bucket);
    const std::string length = limit < kMicrosPerMilli ? std::format("{} us", limit)
                                                       : std::format("{:.0f} ms", limit / kMicrosPerMilli);
    text += std::format("; {} {}: {}", last ? "over" : "to", length, waits.by_length.at(bucket));
  }
  return text;
}

}  // namespace foc
