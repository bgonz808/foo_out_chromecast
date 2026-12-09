// What the Chromecast preview costs foobar2000's UI thread: the processor cycles of each message
// it handles there (a tick with the paint it causes, a paint), told as an event every ten seconds
// - how many, the median and the most, and the cycles a second. A test aid, off unless the
// unlisted setting foo_out_chromecast.video.preview_ui_cost is 1; nothing is allocated per
// message (an event's text is made once every ten seconds).
#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <span>

#include "component/video/video_board.h"
#include "core/attributes.h"
#include "core/diagnostics/own_heap.h"

namespace foc::preview {

class UiCost {
 public:
  using Clock = std::chrono::steady_clock;

  explicit UiCost(bool on) noexcept : on_(on) {}

  // A message's work, measured from construction to destruction; one inside another (a paint
  // inside a tick) counts as part of the outer one.
  class Timed {
   public:
    explicit Timed(UiCost& cost FOC_LIFETIMEBOUND) noexcept : cost_(cost), outer_(cost.on_ && !cost.inside_) {
      if (outer_) {
        cost_.inside_ = true;
        (void)QueryThreadCycleTime(GetCurrentThread(), &started_);
      }
    }
    ~Timed() {
      if (outer_) {
        ULONG64 ended = 0;
        (void)QueryThreadCycleTime(GetCurrentThread(), &ended);
        cost_.inside_ = false;
        cost_.add(ended - started_);
      }
    }
    Timed(const Timed&) = delete;
    Timed& operator=(const Timed&) = delete;
    Timed(Timed&&) = delete;
    Timed& operator=(Timed&&) = delete;

   private:
    ULONG64 started_ = 0;
    UiCost& cost_;
    bool outer_;
  };

 private:
  static constexpr std::size_t kMost = 2048;  // messages kept a period (more: the rest counted, not kept)
  static constexpr std::chrono::seconds kPeriod{10};

  void add(std::uint64_t cycles) noexcept {
    const Clock::time_point now = Clock::now();
    if (since_ == Clock::time_point{}) {
      since_ = now;
    }
    if (kept_ < kMost) {
      samples_.at(kept_++) = cycles;
    }
    ++count_;
    total_ += cycles;
    if (now - since_ >= kPeriod) {
      tell(now);
    }
  }

  void tell(Clock::time_point now) noexcept {
    constexpr double kThousand = 1000.0;
    const std::span<std::uint64_t> kept = std::span(samples_).first(kept_);
    const auto middle = kept.begin() + static_cast<std::ptrdiff_t>(kept.size() / 2);
    std::ranges::nth_element(kept, middle);
    const std::uint64_t median = kept.empty() ? 0 : *middle;
    const std::uint64_t most = kept.empty() ? 0 : *std::ranges::max_element(kept);
    const double seconds = std::chrono::duration<double>(now - since_).count();
    // Our code's allocations meanwhile, on every thread (own_heap.h: counted exactly), and the
    // blocks held now - the preview's churn, while nothing else of ours runs.
    const own_heap::Figures heap = own_heap::figures();
    const std::uint64_t allocations = heap.allocations - allocations_;
    allocations_ = heap.allocations;
    try {
      VideoBoard::instance().add_event(std::format(
          "Preview: the UI thread, {:.1f} s: {} messages, median {:.1f} k cycles, most {:.1f} k, {:.2f} M "
          "cycles "
          "a second; our allocations {:.1f} a second, {} blocks held",
          seconds, count_, static_cast<double>(median) / kThousand, static_cast<double>(most) / kThousand,
          static_cast<double>(total_) / (kThousand * kThousand) / seconds,
          static_cast<double>(allocations) / seconds, heap.blocks));
    } catch (const std::exception&) {
      since_ = now;  // (not told: the next period is)
    }
    since_ = now;
    kept_ = 0;
    count_ = 0;
    total_ = 0;
  }

  std::array<std::uint64_t, kMost> samples_{};
  Clock::time_point since_;
  std::uint64_t total_ = 0;
  std::uint64_t allocations_ = own_heap::figures().allocations;
  std::size_t kept_ = 0;
  std::size_t count_ = 0;
  bool on_;
  bool inside_ = false;
};

}  // namespace foc::preview
