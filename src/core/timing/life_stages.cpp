#include "life_stages.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

#include "core/trace.h"

namespace foc::life_stages {
namespace {

using Clock = std::chrono::steady_clock;

struct Counted {
  std::atomic<std::uint32_t> count{0};
  std::atomic<std::uint32_t> last_us{0};
  std::atomic<std::uint32_t> longest_us{0};
};

struct Kept {
  std::array<std::array<Counted, 2>, kParts> parts;
  std::array<std::atomic<std::uint32_t>, kGapLimitsMs.size() + 1> gaps{};
  // When the last stream ended (the clock's own count); 0: none has, or the next began.
  std::atomic<Clock::rep> ended{0};
};

Kept& kept() noexcept {
  static Kept all;
  return all;
}

constexpr std::array<std::string_view, kParts> kNames{"Encoder",
                                                      "Encoder's thread",
                                                      "Conversion on the card",
                                                      "Layout",
                                                      "Host",
                                                      "Host's window",
                                                      "Shared textures",
                                                      "Shared textures opened",
                                                      "Shared texture's first copy",
                                                      "First picture",
                                                      "First frame out",
                                                      "Picture thread"};

}  // namespace

std::string_view name(Part part) noexcept {
  const auto index = static_cast<std::size_t>(part);
  return index < kNames.size() ? kNames.at(index) : std::string_view{};
}

void took(Part part, Way way, std::chrono::microseconds time) noexcept {
  const auto index = static_cast<std::size_t>(part);
  if (index >= kParts) {
    return;
  }
  const auto micros = static_cast<std::uint32_t>(
      std::clamp<std::chrono::microseconds::rep>(time.count(), 0, std::numeric_limits<std::uint32_t>::max()));
  Counted& counted = kept().parts.at(index).at(static_cast<std::size_t>(way));
  counted.count.fetch_add(1, std::memory_order_relaxed);
  counted.last_us.store(micros, std::memory_order_relaxed);
  std::uint32_t longest = counted.longest_us.load(std::memory_order_relaxed);
  while (micros > longest &&
         !counted.longest_us.compare_exchange_weak(longest, micros, std::memory_order_relaxed)) {
  }
  trace::life_stage(name(part), way == Way::SetUp, micros);
}

void stream_ended() noexcept {
  kept().ended.store(std::max<Clock::rep>(Clock::now().time_since_epoch().count(), 1),
                     std::memory_order_relaxed);
}

void stream_began() noexcept {
  const Clock::rep ended = kept().ended.exchange(0, std::memory_order_relaxed);
  if (ended == 0) {
    return;
  }
  const auto gap = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch() -
                                                                         Clock::duration(ended));
  const auto ms = static_cast<std::uint32_t>(
      std::clamp<std::chrono::milliseconds::rep>(gap.count(), 0, std::numeric_limits<std::uint32_t>::max()));
  std::size_t bucket = 0;
  while (bucket < kGapLimitsMs.size() && ms > kGapLimitsMs.at(bucket)) {
    ++bucket;
  }
  kept().gaps.at(bucket).fetch_add(1, std::memory_order_relaxed);
  trace::stream_gap(ms);
}

Snapshot snapshot() noexcept {
  Snapshot now;
  for (std::size_t part = 0; part < kParts; ++part) {
    for (std::size_t way = 0; way < 2; ++way) {
      const Counted& counted = kept().parts.at(part).at(way);
      now.parts.at(part).at(way) = Figures{.count = counted.count.load(std::memory_order_relaxed),
                                           .last_us = counted.last_us.load(std::memory_order_relaxed),
                                           .longest_us = counted.longest_us.load(std::memory_order_relaxed)};
    }
  }
  for (std::size_t bucket = 0; bucket < now.gaps.size(); ++bucket) {
    now.gaps.at(bucket) = kept().gaps.at(bucket).load(std::memory_order_relaxed);
  }
  return now;
}

void reset() noexcept {
  for (auto& part : kept().parts) {
    for (Counted& counted : part) {
      counted.count.store(0);
      counted.last_us.store(0);
      counted.longest_us.store(0);
    }
  }
  for (auto& bucket : kept().gaps) {
    bucket.store(0);
  }
  kept().ended.store(0);
}

}  // namespace foc::life_stages
