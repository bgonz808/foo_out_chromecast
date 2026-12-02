// Where a chart puts things (core/charts/chart_geometry.h), asked the awkward questions: a
// value on a bucket's edge, in the open last bucket, far beyond it; counts too long for a
// bar; marks on the same pixel, at the chart's edges, more than the chart is wide. The page
// that draws with these was seen wrong on a real screen (2026-12-01: a mark dropped because
// its neighbour's words were in the way; a tall bar with no number) - these are the guards.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <vector>

#include "core/charts/chart_geometry.h"
#include "core/rolling_counts.h"
#include "core/video/stats/stage_timing.h"
#include "testing.h"

namespace {

using foc::charts::axis_position;
using foc::charts::compact_count;
using foc::charts::Label;
using foc::charts::place_labels;
using foc::video::StageScale;

constexpr int kSlot = 32;
// Where a label that got no place "is", for the checks that read a place: nowhere near.
constexpr int kNowhere = -1000000;

int at(const std::optional<int>& start) {
  return start.value_or(kNowhere);
}

FOC_TEST(a_mark_falls_within_its_own_bar) {
  const std::span<const std::uint32_t> edges(StageScale::kEdges);
  // Every value's place on the axis is inside the bar the histogram counts it in: a mark
  // is never drawn under a neighbour's bar.
  int before = 0;
  constexpr std::uint32_t kUpTo = 80000;
  constexpr std::uint32_t kStep = 7;
  for (std::uint32_t value = 0; value < kUpTo; value += kStep) {
    const auto bucket = static_cast<int>(foc::RollingCounts<StageScale>::bucket_of(value));
    const int at = axis_position(value, kSlot, edges);
    FOC_CHECK(at >= bucket * kSlot && at <= (bucket + 1) * kSlot);
    FOC_CHECK(at >= before);  // and the axis never runs backwards
    before = at;
  }
  // On an edge: at its bar's left. Half way through a bucket: half way along its bar.
  FOC_CHECK(axis_position(0, kSlot, edges) == 0);
  FOC_CHECK(axis_position(50, kSlot, edges) == kSlot);
  FOC_CHECK(axis_position(75, kSlot, edges) == kSlot + (kSlot / 2));
  FOC_CHECK(axis_position(1000, kSlot, edges) == 6 * kSlot);
  // The last bucket is open: taken as one more doubling, and nothing is drawn past its end.
  const int buckets = static_cast<int>(edges.size());
  FOC_CHECK(axis_position(33333, kSlot, edges) == (buckets - 1) * kSlot);
  FOC_CHECK(axis_position(50000, kSlot, edges) == ((buckets - 1) * kSlot) + (kSlot / 2));
  FOC_CHECK(axis_position(66666, kSlot, edges) == buckets * kSlot);
  FOC_CHECK(axis_position(4000000000U, kSlot, edges) == buckets * kSlot);
}

FOC_TEST(an_axis_of_nothing_or_of_one_bucket_is_no_trouble) {
  FOC_CHECK(axis_position(5, kSlot, {}) == 0);
  constexpr std::array<std::uint32_t, 1> kOne{0};
  FOC_CHECK(axis_position(0, kSlot, kOne) == 0);
  FOC_CHECK(axis_position(1, kSlot, kOne) == kSlot);  // (from 0 a doubling is nothing: one unit)
  FOC_CHECK(axis_position(9, 0, kOne) == 0);
  // Edges at the very top of the range: no overflow in "one more doubling".
  constexpr std::array<std::uint32_t, 2> kHigh{0, 3000000000U};
  FOC_CHECK(axis_position(3000000000U, kSlot, kHigh) == kSlot);
  FOC_CHECK(axis_position(4294967295U, kSlot, kHigh) <= 2 * kSlot);
}

FOC_TEST(a_count_is_written_short_enough_for_its_bar_and_never_more_than_it_is) {
  FOC_CHECK(compact_count(0) == "0");
  FOC_CHECK(compact_count(9999) == "9999");
  FOC_CHECK(compact_count(10000) == "10k");
  FOC_CHECK(compact_count(13311) == "13k");
  FOC_CHECK(compact_count(13999) == "13k");
  FOC_CHECK(compact_count(999999) == "999k");
  FOC_CHECK(compact_count(1000000) == "1.0M");
  FOC_CHECK(compact_count(1250000) == "1.2M");
  FOC_CHECK(compact_count(9999999) == "9.9M");
  FOC_CHECK(compact_count(12345678) == "12M");
  FOC_CHECK(compact_count(18446744073709551615ULL).size() <= 15);
}

// What must hold of any placement: within the chart; no two labels nearer than the gap;
// in the ticks' order; and the ends are the last to go.
bool sound(std::span<const Label> labels, std::span<const std::optional<int>> starts, int left, int right, int gap) {
  std::vector<std::size_t> order(labels.size());
  for (std::size_t index = 0; index < order.size(); ++index) {
    order[index] = index;
  }
  std::ranges::stable_sort(order, [labels](std::size_t one, std::size_t other) {
    return labels[one].tick < labels[other].tick;
  });
  std::optional<int> free_from;
  bool inner_shown = false;
  for (std::size_t place = 0; place < order.size(); ++place) {
    const std::size_t index = order[place];
    if (!starts[index].has_value()) {
      continue;
    }
    const int start = at(starts[index]);
    inner_shown = inner_shown || (place != 0 && place + 1 != order.size());
    if (start < left || start + labels[index].width > right) {
      return false;
    }
    if (free_from.has_value() && start < free_from.value_or(start)) {
      return false;
    }
    free_from = start + labels[index].width + gap;
  }
  return !inner_shown || order.empty() ||
         (starts[order.front()].has_value() && starts[order.back()].has_value());
}

constexpr int kLeft = 20;
constexpr int kRight = 520;
constexpr int kGap = 6;

FOC_TEST(a_label_alone_is_centred_on_its_tick_and_kept_within_the_chart) {
  constexpr int kWidth = 30;
  const std::array<Label, 1> middle{{{.tick = 200, .width = kWidth}}};
  FOC_CHECK(place_labels(middle, kLeft, kRight, kGap).front() == 200 - (kWidth / 2));
  const std::array<Label, 1> at_left{{{.tick = kLeft, .width = kWidth}}};
  FOC_CHECK(place_labels(at_left, kLeft, kRight, kGap).front() == kLeft);
  const std::array<Label, 1> at_right{{{.tick = kRight, .width = kWidth}}};
  FOC_CHECK(place_labels(at_right, kLeft, kRight, kGap).front() == kRight - kWidth);
  // Two with room between them: each on its own tick, as if alone.
  const std::array<Label, 2> apart{{{.tick = 100, .width = kWidth}, {.tick = 300, .width = kWidth}}};
  const auto placed = place_labels(apart, kLeft, kRight, kGap);
  FOC_CHECK(placed.at(0) == 100 - (kWidth / 2) && placed.at(1) == 300 - (kWidth / 2));
  FOC_CHECK(place_labels({}, kLeft, kRight, kGap).empty());
}

FOC_TEST(marks_on_one_pixel_all_keep_their_words) {
  // The page's own case: min, med, p90 all 0.00 and p99, max just beyond - five ticks
  // within a few pixels. Every one is placed, side by side, in order, about the ticks.
  constexpr int kWidth = 28;
  const std::array<Label, 5> crowd{{{.tick = 240, .width = kWidth},
                                    {.tick = 240, .width = kWidth},
                                    {.tick = 240, .width = kWidth},
                                    {.tick = 243, .width = kWidth},
                                    {.tick = 247, .width = kWidth}}};
  const auto placed = place_labels(crowd, kLeft, kRight, kGap);
  FOC_CHECK(sound(crowd, placed, kLeft, kRight, kGap));
  for (std::size_t index = 0; index < crowd.size(); ++index) {
    FOC_CHECK(placed.at(index).has_value());
    if (index != 0) {
      FOC_CHECK(at(placed.at(index)) == at(placed.at(index - 1)) + kWidth + kGap);  // side by side
    }
  }
  // Spread about the middle of their ticks, not all pushed to one side.
  const int middle = (at(placed.front()) + at(placed.back()) + kWidth) / 2;
  FOC_CHECK(middle >= 240 && middle <= 247);

  // The same crowd at the chart's left edge (the usual place: small values): it starts
  // at the edge and runs right - nothing off the page, nothing lost.
  std::array<Label, 5> at_edge = crowd;
  for (Label& label : at_edge) {
    label.tick -= 240 - kLeft;
  }
  const auto edge = place_labels(at_edge, kLeft, kRight, kGap);
  FOC_CHECK(sound(at_edge, edge, kLeft, kRight, kGap));
  FOC_CHECK(edge.front() == kLeft);
  FOC_CHECK(std::ranges::all_of(edge, [](const std::optional<int>& start) { return start.has_value(); }));
  // And at the right edge: it ends at the edge.
  std::array<Label, 5> at_far = crowd;
  for (Label& label : at_far) {
    label.tick += kRight - 247;
  }
  const auto far = place_labels(at_far, kLeft, kRight, kGap);
  FOC_CHECK(sound(at_far, far, kLeft, kRight, kGap));
  FOC_CHECK(at(far.back()) + kWidth == kRight);
}

FOC_TEST(labels_given_out_of_order_come_back_by_their_own_index) {
  const std::array<Label, 3> mixed{{{.tick = 400, .width = 30}, {.tick = 100, .width = 40}, {.tick = 250, .width = 20}}};
  const auto placed = place_labels(mixed, kLeft, kRight, kGap);
  FOC_CHECK(placed.at(0) == 385 && placed.at(1) == 80 && placed.at(2) == 240);
}

FOC_TEST(a_chart_too_narrow_for_its_labels_drops_the_crowded_middle_first) {
  // Room for three of five: the ends stay, and of the middle the one left is the one
  // whose tick stands most apart.
  constexpr int kWidth = 30;
  const std::array<Label, 5> five{{{.tick = 20, .width = kWidth},
                                   {.tick = 24, .width = kWidth},
                                   {.tick = 26, .width = kWidth},
                                   {.tick = 70, .width = kWidth},
                                   {.tick = 120, .width = kWidth}}};
  constexpr int kNarrow = kLeft + (3 * kWidth) + (2 * kGap);
  const auto placed = place_labels(five, kLeft, kNarrow, kGap);
  FOC_CHECK(sound(five, placed, kLeft, kNarrow, kGap));
  FOC_CHECK(placed.at(0).has_value() && placed.at(4).has_value());
  FOC_CHECK(!placed.at(1).has_value() && !placed.at(2).has_value() && placed.at(3).has_value());
  // Room for one: the first. Room for none: none - and no endless trying.
  const auto one = place_labels(five, kLeft, kLeft + kWidth, kGap);
  FOC_CHECK(one.at(0).has_value());
  FOC_CHECK(std::ranges::count_if(one, [](const std::optional<int>& start) { return start.has_value(); }) == 1);
  const auto none = place_labels(five, kLeft, kLeft + kWidth - 1, kGap);
  FOC_CHECK(std::ranges::none_of(none, [](const std::optional<int>& start) { return start.has_value(); }));
  // A chart turned inside out (right before left) is no room either.
  // NOLINTNEXTLINE(readability-suspicious-call-argument): swapped on purpose
  const auto inverted = place_labels(five, kRight, kLeft, kGap);
  FOC_CHECK(std::ranges::none_of(inverted, [](const std::optional<int>& start) { return start.has_value(); }));
}

FOC_TEST(any_set_of_marks_is_placed_soundly) {
  // Thousands of made-up charts: up to eight marks, anywhere (off the chart too), any
  // width, any chart width. Whatever comes back is within the chart, apart by the gap
  // and in order; all are placed whenever all can fit; one that nothing crowds sits on
  // its tick.
  std::uint32_t state = 20261201;
  const auto next = [&state](std::uint32_t below) {
    constexpr std::uint32_t kMultiplier = 1664525;
    constexpr std::uint32_t kIncrement = 1013904223;
    constexpr std::uint32_t kShift = 8;
    state = (state * kMultiplier) + kIncrement;
    return (state >> kShift) % below;
  };
  constexpr int kCharts = 5000;
  constexpr std::uint32_t kMost = 8;
  for (int chart = 0; chart < kCharts; ++chart) {
    const int left = static_cast<int>(next(40));
    const int right = left + static_cast<int>(next(600));
    const int gap = static_cast<int>(next(9));
    std::vector<Label> labels(next(kMost + 1));
    int needed = 0;
    for (Label& label : labels) {
      // Crowded as often as not: half the ticks within a few pixels of the one before.
      label.tick = left - 30 + static_cast<int>(next(static_cast<std::uint32_t>(right - left) + 60));
      label.width = 1 + static_cast<int>(next(60));
      needed += label.width;
    }
    for (std::size_t index = 1; index < labels.size(); index += 2) {
      labels[index].tick = labels[index - 1].tick + static_cast<int>(next(4));
    }
    needed += gap * (static_cast<int>(labels.size()) - 1);
    const auto placed = place_labels(labels, left, right, gap);
    FOC_CHECK(placed.size() == labels.size());
    FOC_CHECK(sound(labels, placed, left, right, gap));
    if (!labels.empty() && needed <= right - left) {
      FOC_CHECK(std::ranges::all_of(placed, [](const std::optional<int>& start) { return start.has_value(); }));
    }
    // One mark alone in the chart's middle: exactly on its tick.
    if (labels.size() == 1 && placed.front().has_value()) {
      const Label& only = labels.front();
      const int centred = only.tick - (only.width / 2);
      if (centred >= left && centred + only.width <= right) {
        FOC_CHECK(std::abs(at(placed.front()) - centred) <= 1);
      }
    }
  }
}

}  // namespace
