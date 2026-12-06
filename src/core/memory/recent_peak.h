// The largest of the values noted over the last `span` - for room that is made smaller only
// once its need has stayed small that long (timed elasticity, the user, 2026-12-06: "How to
// do the timed elasticity? That way we aren't permanently stuck on holding the extra
// memory?"). Room grows at once; it shrinks when the span's peak says so - not after one
// quiet minute, only to be grown again when the picture is busy again (the frame ring did
// that: 13.5 MB made, then 33.5 MB again, its pages first-touched each time - ~500 page
// faults a second for 10-15 s; seen in a trace of the user's cast).
//
// The span is cut into Slots slots; a value noted goes to its slot's maximum, and a slot
// older than the span counts for nothing - so the peak forgets in steps of span / Slots,
// whatever how often values are noted. Fixed size: nothing allocated.
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace foc {

template <std::size_t Slots>
class RecentPeak {
 public:
  using Clock = std::chrono::steady_clock;

  // span zero: nothing is remembered - peak() is 0.
  explicit RecentPeak(Clock::duration span) noexcept
      : slot_(span > Clock::duration::zero() ? std::max(span / static_cast<std::int64_t>(Slots), Clock::duration{1})
                                             : Clock::duration::zero()) {}

  void note(Clock::time_point at, std::size_t value) noexcept {
    if (slot_ == Clock::duration::zero()) {
      return;
    }
    const std::int64_t index = at.time_since_epoch() / slot_;
    Slot& slot = slots_.at(static_cast<std::size_t>(index % static_cast<std::int64_t>(Slots)));
    if (slot.index != index) {
      slot = Slot{.index = index, .most = 0};
    }
    slot.most = std::max(slot.most, value);
  }

  // The largest value noted within the span before `at` (0: none).
  [[nodiscard]] std::size_t peak(Clock::time_point at) const noexcept {
    if (slot_ == Clock::duration::zero()) {
      return 0;
    }
    const std::int64_t index = at.time_since_epoch() / slot_;
    std::size_t most = 0;
    for (const Slot& slot : slots_) {
      if (slot.index <= index && slot.index > index - static_cast<std::int64_t>(Slots)) {
        most = std::max(most, slot.most);
      }
    }
    return most;
  }

  // Everything noted forgotten.
  void clear() noexcept { slots_.fill(Slot{}); }

 private:
  struct Slot {
    std::int64_t index = std::numeric_limits<std::int64_t>::min();  // which span / Slots of time
    std::size_t most = 0;
  };

  Clock::duration slot_;
  std::array<Slot, Slots> slots_{};
};

}  // namespace foc
