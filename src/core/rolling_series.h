// Two more statistics primitives for "what has it been like lately", beside
// RollingCounts: values over time, for charts.
//
// RollingSeries keeps the last N values of something measured at a steady step (a
// bitrate each second): the line on a chart.
//
// RollingGrid keeps the last N columns of a small set of counters (bytes by frame
// type each second; keyframe gaps by length every ten seconds): a heat map, time
// along one side and the rows along the other, each cell shaded by its count.
//
// Both are fixed in size, store no samples beyond their window, and never allocate.
// One thread adds; whoever shows them copies the object under its own lock.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace foc {

template <typename Value, std::size_t Length>
class RollingSeries {
 public:
  static constexpr std::size_t kLength = Length;

  void push(const Value& value) noexcept {
    values_.at(static_cast<std::size_t>(pushed_ % Length)) = value;
    ++pushed_;
  }

  // How many values have ever been pushed, and how many of them are still kept.
  [[nodiscard]] std::uint64_t pushed() const noexcept { return pushed_; }
  [[nodiscard]] std::size_t size() const noexcept {
    return static_cast<std::size_t>(std::min<std::uint64_t>(pushed_, Length));
  }

  // The value pushed `ago` steps before the latest: 0 is the latest. An empty value
  // if that far back is not kept.
  [[nodiscard]] Value ago(std::size_t ago) const noexcept {
    if (ago >= size()) {
      return Value{};
    }
    return values_.at(static_cast<std::size_t>((pushed_ - 1 - ago) % Length));
  }

  // The smallest value kept. Empty value if none.
  [[nodiscard]] Value smallest() const noexcept {
    if (size() == 0) {
      return Value{};
    }
    Value result = values_.front();
    for (std::size_t index = 1; index < size(); ++index) {
      result = std::min(result, values_.at(index));
    }
    return result;
  }

  // The value below which `percent` in a hundred of those kept fall: 50 for the
  // median. Exact (the values are sorted for it), so meant for whoever shows the
  // figures, not for the thread that adds them. Empty value if none.
  [[nodiscard]] Value percentile(std::size_t percent) const noexcept {
    constexpr std::size_t kWhole = 100;
    const std::size_t count = size();
    if (count == 0) {
      return Value{};
    }
    std::array<Value, Length> sorted = values_;
    const auto end = sorted.begin() + static_cast<std::ptrdiff_t>(count);
    std::sort(sorted.begin(), end);
    return sorted.at(std::min(count - 1, (count * percent) / kWhole));
  }

  // The largest value kept: the top of a chart's scale. Empty value if none.
  [[nodiscard]] Value largest() const noexcept {
    Value result{};
    for (std::size_t index = 0; index < size(); ++index) {
      result = std::max(result, values_.at(index));
    }
    return result;
  }

 private:
  std::array<Value, Length> values_{};
  std::uint64_t pushed_ = 0;
};

template <std::size_t Rows, std::size_t Columns>
class RollingGrid {
 public:
  static constexpr std::size_t kRows = Rows;
  static constexpr std::size_t kColumns = Columns;
  using Column = std::array<std::uint32_t, Rows>;

  // Adds to one cell of the column being filled. A cell stops at the largest number
  // it can hold instead of wrapping round.
  void add(std::size_t row, std::uint32_t amount) noexcept {
    std::uint32_t& cell = open_.at(row);
    cell = amount > UINT32_MAX - cell ? UINT32_MAX : cell + amount;
  }

  // Finishes the column being filled and starts an empty one.
  void advance() noexcept {
    closed_.push(open_);
    open_ = Column{};
  }

  // Finished columns kept, and one of them: `ago` 0 is the latest finished. All
  // zeros if that far back is not kept.
  [[nodiscard]] std::size_t columns() const noexcept { return closed_.size(); }
  [[nodiscard]] Column ago(std::size_t ago) const noexcept { return closed_.ago(ago); }
  // The column still being filled.
  [[nodiscard]] Column open() const noexcept { return open_; }

  // The largest cell among the finished columns: what the darkest shade stands for.
  [[nodiscard]] std::uint32_t largest() const noexcept {
    std::uint32_t result = 0;
    for (std::size_t column = 0; column < columns(); ++column) {
      for (const std::uint32_t cell : closed_.ago(column)) {
        result = std::max(result, cell);
      }
    }
    return result;
  }

 private:
  RollingSeries<Column, Columns> closed_;
  Column open_{};
};

}  // namespace foc
