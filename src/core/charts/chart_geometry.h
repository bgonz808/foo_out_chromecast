// Where things go on a chart, as numbers only: nothing here draws. The pages paint with
// these (component/pages/charts.h), and the tests ask them the awkward questions - a
// value on a bucket's edge, six labels wanted on the same pixel, a chart narrower than
// its labels - without a window.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace foc::charts {

// Where a value falls along a histogram's axis, in pixels from its left edge: its
// bucket (`edges` are the buckets' lower edges, rising, the first one 0; each bucket is
// `slot` pixels wide), and how far through that bucket it is. The last bucket has no
// upper edge: it is taken as one more doubling, and a value beyond that stays at its end.
[[nodiscard]] int axis_position(std::uint32_t value, int slot, std::span<const std::uint32_t> edges) noexcept;

// A count short enough for a narrow bar: as it is up to 9999, then "13k", "999k",
// "1.2M", "12M". Rounded down: a bar never claims more than it has.
[[nodiscard]] std::string compact_count(std::uint64_t count);

// A label wanted centred on a tick.
struct Label {
  int tick = 0;   // where its tick is, in pixels
  int width = 0;  // how wide its text is
};

// Where each label's text starts, so that none runs into another and all stay within
// [left, right): each as near to centred on its own tick as its neighbours allow (a
// crowd of them is spread evenly about the middle of its ticks, in the ticks' order),
// with `gap` pixels between two. The ticks stay where they are; a line from tick to
// label says whose it is.
//
// If the labels cannot all fit the width, some get no place (nullopt): of those that
// are neither the first nor the last tick, the one whose tick is nearest a neighbour's
// goes first - the ends say the range, and a crowd says one thing several times.
[[nodiscard]] std::vector<std::optional<int>> place_labels(std::span<const Label> labels, int left, int right,
                                                           int gap);

// A bar `height` pixels tall shared among several series (`counts`: one each, the
// bottom one first): each one's part of it, in pixels. The parts add up to `height`,
// each by its share of the counts - but a series that has any count at all gets a
// pixel while there is one to give, taken from the largest part: one keyframe among
// thousands of other frames is what such a bar is looked at for.
[[nodiscard]] std::vector<int> split_bar(int height, std::span<const std::uint64_t> counts);

// A piece of text's place.
struct Box {
  int left = 0;
  int top = 0;
  int right = 0;  // one past its last pixel, as is `bottom`
  int bottom = 0;
};

// Which of `boxes` to draw so that no two drawn ones overlap: they are taken in the
// order given - the most wanted first - and one that would overlap one already taken
// is left out. (A bar's number is wider than a narrow bar; it may reach over its
// neighbours where they have no number of their own in the way.)
[[nodiscard]] std::vector<bool> keep_clear(std::span<const Box> boxes);

}  // namespace foc::charts
