#include "holdings.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/sync.h"
#include "core/trace.h"

namespace foc::holdings {
namespace {

constexpr std::array<std::string_view, kParts> kPartNames{"Stream server", "Device session", "Picture thread",
                                                          "Encoder", "Visualizer"};
constexpr std::array<std::string_view, 5> kStateNames{"none", "setting up", "in use", "kept", "letting go"};

class Book {
 public:
  static Book& instance() {
    static Book book;
    return book;
  }

  // The change this made, if it is one to tell.
  [[nodiscard]] std::optional<Change> set(Part part, State state, std::string_view why,
                                          std::optional<Clock::time_point> until) FOC_EXCLUDES(mutex_) {
    const Clock::time_point now = Clock::now();
    const MutexLock lock(mutex_);
    Row& row = rows_.at(static_cast<std::size_t>(part));
    version_.fetch_add(1, std::memory_order_relaxed);
    if (row.state == state) {
      row.why = why;
      row.until = until;
      return std::nullopt;
    }
    Change change{.at = now,
                  .part = part,
                  .from = row.state,
                  .to = state,
                  .why = std::string(why),
                  .after = since(row, now)};
    row = Row{.state = state, .since = now, .why = std::string(why), .until = until};
    keep(change);
    return change;
  }

  [[nodiscard]] Change note(Part part, std::string_view what) FOC_EXCLUDES(mutex_) {
    const Clock::time_point now = Clock::now();
    const MutexLock lock(mutex_);
    const Row& row = rows_.at(static_cast<std::size_t>(part));
    version_.fetch_add(1, std::memory_order_relaxed);
    Change change{.at = now,
                  .part = part,
                  .from = row.state,
                  .to = row.state,
                  .why = std::string(what),
                  .after = since(row, now)};
    keep(change);
    return change;
  }

  [[nodiscard]] Snapshot snapshot() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return Snapshot{.rows = rows_, .changes = std::vector<Change>(changes_.begin(), changes_.end())};
  }

  void reset() FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    rows_ = {};
    changes_.clear();
    version_.fetch_add(1, std::memory_order_relaxed);
  }

  [[nodiscard]] std::uint64_t version() const noexcept { return version_.load(std::memory_order_relaxed); }

 private:
  // How long `row` has been in its state (a part never set: no time).
  [[nodiscard]] static std::chrono::milliseconds since(const Row& row, Clock::time_point now) noexcept {
    return row.since == Clock::time_point{}
               ? std::chrono::milliseconds(0)
               : std::chrono::duration_cast<std::chrono::milliseconds>(now - row.since);
  }

  void keep(const Change& change) FOC_REQUIRES(mutex_) {
    if (changes_.size() == kChanges) {
      changes_.pop_front();
    }
    changes_.push_back(change);
  }

  mutable Mutex mutex_;
  std::array<Row, kParts> rows_ FOC_GUARDED_BY(mutex_);
  std::deque<Change> changes_ FOC_GUARDED_BY(mutex_);
  std::atomic<std::uint64_t> version_{0};
};

std::atomic<Listener>& listener_slot() noexcept {
  static std::atomic<Listener> told{nullptr};
  return told;
}

void tell(const Change& change) {
  trace::holding(name(change.part), name(change.from), name(change.to), change.why,
                 static_cast<std::uint32_t>(change.after.count()));
  if (const Listener told = listener_slot().load(); told != nullptr) {
    told(change);
  }
}

}  // namespace

std::string_view name(Part part) noexcept {
  return kPartNames.at(static_cast<std::size_t>(part));
}

std::string_view name(State state) noexcept {
  return kStateNames.at(static_cast<std::size_t>(state));
}

void set(Part part, State state, std::string_view why, std::optional<Clock::time_point> until) noexcept {
  try {
    if (const std::optional<Change> change = Book::instance().set(part, state, why, until)) {
      tell(*change);
    }
  } catch (...) {  // NOLINT(bugprone-empty-catch)
    // No memory for a record, or a listener that failed: the record is left out. What it
    // records goes on.
  }
}

void note(Part part, std::string_view what) noexcept {
  try {
    tell(Book::instance().note(part, what));
  } catch (...) {  // NOLINT(bugprone-empty-catch)
    // As in set().
  }
}

Snapshot snapshot() {
  return Book::instance().snapshot();
}

std::uint64_t version() {
  return Book::instance().version();
}

std::string text(const Change& change) {
  if (change.from == change.to) {
    return std::format("{}: {} ({} for {} ms)", name(change.part), change.why, name(change.from),
                       change.after.count());
  }
  std::string words = std::format("{}: {} -> {} after {} ms", name(change.part), name(change.from),
                                  name(change.to), change.after.count());
  if (!change.why.empty()) {
    words += std::format(" ({})", change.why);
  }
  return words;
}

void set_listener(Listener listener) noexcept {
  listener_slot().store(listener);
}

void reset() {
  Book::instance().reset();
}

}  // namespace foc::holdings
