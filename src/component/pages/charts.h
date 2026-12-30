// The drawing shared by the pages that show statistics: foobar2000's colours and
// font, and a Canvas that lays rows out top to bottom - text, level bars with their
// history strips, histograms with named marks, timelines. Everything is painted by
// hand in the theme's colours, so the pages follow dark mode without themed controls.
//
// The charts read the shared statistics primitives: RollingCounts' counts for
// histograms, RollingSeries for histories and timelines.
//
// A painting asks the heap for nothing (the user, 2026-12-06: "a churn is not good"): text
// is made and converted in room on the stack (core/text/fixed_text.h, WideText here), and
// a chart's working lists come from an arena on the stack (core/memory/stack_arena.h). And
// only what is painted is drawn: a row outside the clip box - all but the strip a scroll
// uncovered, say - is stepped over, its words not even converted.
#pragma once

#include <SDK/foobar2000.h>

#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory_resource>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/attributes.h"
#include "core/charts/chart_geometry.h"
#include "core/memory/stack_arena.h"
#include "core/text/fixed_text.h"

namespace foc {

// Text as Windows draws it (UTF-16), converted into room of its own on the stack; longer
// than its room, on the heap - whole, never cut.
template <std::size_t Room>
class WideText {
 public:
  // (The text's size goes with its letters to every call: no terminating nought is needed.)
  // NOLINTBEGIN(bugprone-suspicious-stringview-data-usage)
  explicit WideText(std::string_view text) {
    if (text.empty()) {
      return;
    }
    const int asked = static_cast<int>(text.size());
    const int written =
        MultiByteToWideChar(CP_UTF8, 0, text.data(), asked, room_.data(), static_cast<int>(room_.size()));
    if (written > 0) {
      size_ = written;
      return;
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, text.data(), asked, nullptr, 0);
    if (needed > 0) {
      spill_.resize(static_cast<std::size_t>(needed));
      MultiByteToWideChar(CP_UTF8, 0, text.data(), asked, spill_.data(), needed);
      spilled_ = true;
    }
  }
  // NOLINTEND(bugprone-suspicious-stringview-data-usage)

  [[nodiscard]] const wchar_t* data() const noexcept FOC_LIFETIMEBOUND {
    return spilled_ ? spill_.c_str() : room_.data();
  }
  [[nodiscard]] int size() const noexcept { return spilled_ ? static_cast<int>(spill_.size()) : size_; }
  [[nodiscard]] std::wstring_view view() const noexcept FOC_LIFETIMEBOUND {
    return spilled_ ? std::wstring_view(spill_)
                    : std::wstring_view(room_.data(), static_cast<std::size_t>(size_));
  }

 private:
  std::array<wchar_t, Room> room_{};
  int size_ = 0;
  bool spilled_ = false;
  std::wstring spill_;
};
using WideLine = WideText<kLineRoom>;

inline COLORREF blend(COLORREF first, COLORREF second, int share_of_first_percent) {
  constexpr int kWhole = 100;
  const auto mix = [share_of_first_percent](int from, int other) {
    return ((from * share_of_first_percent) + (other * (kWhole - share_of_first_percent))) / kWhole;
  };
  return RGB(mix(GetRValue(first), GetRValue(second)), mix(GetGValue(first), GetGValue(second)),
             mix(GetBValue(first), GetBValue(second)));
}

// foobar2000's colours and font, falling back to the system's on old versions.
struct Theme {
  COLORREF background = GetSysColor(COLOR_WINDOW);
  COLORREF text = GetSysColor(COLOR_WINDOWTEXT);
  COLORREF accent = GetSysColor(COLOR_HIGHLIGHT);
  COLORREF dim = 0;
  COLORREF track = 0;
  HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
};

inline Theme current_theme() {
  constexpr int kDimShare = 60;
  constexpr int kTrackShare = 15;
  Theme theme;
  ui_config_manager::ptr manager;
  if (ui_config_manager::tryGet(manager)) {
    const auto colour = [&manager](const GUID& what) {
      t_ui_color value = 0;
      return manager->query_color(what, value) ? value
                                               : manager->getSysColor(ui_color_to_sys_color_index(what));
    };
    theme.background = colour(ui_color_background);
    theme.text = colour(ui_color_text);
    theme.accent = colour(ui_color_highlight);
    if (const t_ui_font font = manager->query_font(ui_font_default); font != nullptr) {
      theme.font = font;
    }
  }
  theme.dim = blend(theme.text, theme.background, kDimShare);
  theme.track = blend(theme.text, theme.background, kTrackShare);
  return theme;
}

inline void fill(HDC dc, const RECT& area, COLORREF colour) {
  SetDCBrushColor(dc, colour);
  FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

// One line of text in `place`, where DrawTextW with `format` would put it - left, centred or
// right; at the top, centred or at the bottom; clipped to it - but measured once and drawn by
// ExtTextOutW. DrawTextW's own layout cost the Visualizers page ~0.4-0.6 M cycles a line, a
// line drawn this way a fraction of that (2026-12-07). DrawTextW itself for what this does
// not do: a line too long for its place that wants its ellipsis, prefixes, several lines.
inline void draw_line(HDC dc, const wchar_t* text, int count, const RECT& place, UINT format) {
  constexpr UINT kDone =
      DT_SINGLELINE | DT_NOPREFIX | DT_CENTER | DT_RIGHT | DT_VCENTER | DT_BOTTOM | DT_END_ELLIPSIS;
  const auto through_draw_text = [&] {
    RECT area = place;
    DrawTextW(dc, text, count, &area, format);
  };
  if ((format & DT_SINGLELINE) == 0 || (format & DT_NOPREFIX) == 0 || (format & ~kDone) != 0) {
    through_draw_text();
    return;
  }
  SIZE extent{};
  GetTextExtentPoint32W(dc, text, count, &extent);
  const int width = static_cast<int>(place.right - place.left);
  if ((format & DT_END_ELLIPSIS) != 0 && extent.cx > width) {
    through_draw_text();
    return;
  }
  int across = static_cast<int>(place.left);
  if ((format & DT_RIGHT) != 0) {
    across = static_cast<int>(place.right - extent.cx);
  } else if ((format & DT_CENTER) != 0) {
    across += (width - static_cast<int>(extent.cx)) / 2;
  }
  int down = static_cast<int>(place.top);
  if ((format & DT_VCENTER) != 0) {
    down += (static_cast<int>(place.bottom - place.top) - static_cast<int>(extent.cy)) / 2;
  } else if ((format & DT_BOTTOM) != 0) {
    down = static_cast<int>(place.bottom - extent.cy);
  }
  ExtTextOutW(dc, across, down, ETO_CLIPPED, &place, text, static_cast<UINT>(count), nullptr);
}

inline SIZE extent_of(HDC dc, std::wstring_view text) {
  SIZE extent{};
  GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &extent);
  return extent;
}

// An axis's name for a bucket's lower edge (empty: the edge goes unnamed).
using AxisLabel = Line (*)(std::uint32_t);

// Draws the page top to bottom, keeping track of where the next row goes. Lives for one
// painting.
class Canvas {
 public:
  // A chart's height, in lines of text, unless told otherwise.
  static constexpr int kDefaultChartLines = 4;

  Canvas(HDC dc FOC_LIFETIMEBOUND, const RECT& client, const Theme& theme FOC_LIFETIMEBOUND)
      : dc_(dc),
        theme_(theme),
        line_(line_height(dc)),
        margin_(line_),
        left_(static_cast<int>(client.left) + margin_),
        right_(std::max(static_cast<int>(client.right) - margin_, left_ + (line_ * kMinWidthLines))),
        y_(static_cast<int>(client.top) + margin_) {
    SetBkMode(dc_, TRANSPARENT);
    if (GetClipBox(dc_, &clip_) == ERROR) {
      clip_ = RECT{LONG_MIN / 2, LONG_MIN / 2, LONG_MAX / 2, LONG_MAX / 2};  // (no box: all of it)
    }
  }
  ~Canvas() {
    if (small_font_ != nullptr) {
      DeleteObject(small_font_);
    }
  }
  Canvas(const Canvas&) = delete;
  Canvas& operator=(const Canvas&) = delete;
  Canvas(Canvas&&) = delete;
  Canvas& operator=(Canvas&&) = delete;

  // Whether a band `height` tall from where the next row goes is in what is being painted.
  // One that is not is only stepped over.
  [[nodiscard]] bool shown(int height) const noexcept {
    return y_ < static_cast<int>(clip_.bottom) && y_ + height > static_cast<int>(clip_.top);
  }

  void text(std::string_view content, bool dim = false) {
    if (shown(line_)) {
      const WideLine words(content);
      SetTextColor(dc_, dim ? theme_.dim : theme_.text);
      // Clipped to the page width, with an ellipsis, rather than running off the edge.
      const RECT row{left_, y_, right_, y_ + line_};
      draw_line(dc_, words.data(), words.size(), row, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    y_ += line_ + (line_ / kRowGapDivisor);
  }

  void heading(std::string_view content) {
    y_ += line_ / 2;
    text(content, true);
  }

  // A labelled level: a track `full` wide, filled up to `value`.
  template <typename Series>
  void level(std::string_view label, std::uint32_t value, std::uint32_t full, const Series& history) {
    text(say("{}: {} ms", label, value));
    const RECT track{left_, y_, right_, y_ + (line_ / 2)};
    fill(dc_, track, theme_.track);
    if (full > 0) {
      const auto width = static_cast<LONG>(
          (static_cast<std::int64_t>(track.right - track.left) * std::min(value, full)) / full);
      fill(dc_, RECT{track.left, track.top, track.left + width, track.bottom}, theme_.accent);
    }
    y_ += (line_ / 2) + 1;
    heat_strip(history, full);
    y_ += line_ / 2;
  }

  // Under a level bar, on the same scale: where the level has been over the last
  // ten minutes. The brighter a spot, the more of that time the level sat there.
  template <typename Series>
  void heat_strip(const Series& history, std::uint32_t full) {
    constexpr int kCellWidth = 4;
    constexpr int kFullPercent = 100;
    const int height = std::max(line_ / kStripDivisor, 2);
    if (!shown(height)) {
      y_ += height;
      return;
    }
    const int cells = std::max((right_ - left_) / kCellWidth, 1);
    StackArena<kArenaBytes> arena;
    std::pmr::vector<std::uint32_t> hits(static_cast<std::size_t>(cells), 0, arena.resource());
    if (full > 0) {
      for (std::size_t ago = 0; ago < history.size(); ++ago) {
        const auto cell = (static_cast<std::uint64_t>(std::min<std::uint32_t>(history.ago(ago), full)) *
                           static_cast<std::uint64_t>(cells - 1)) /
                          full;
        ++hits.at(static_cast<std::size_t>(cell));
      }
    }
    const std::uint32_t most = hits.empty() ? 0 : std::ranges::max(hits);
    // Brightness follows the square root of the time spent, from a low floor. A
    // level visited for a second in ten minutes is exactly what one is looking for:
    // linear brightness hides it next to where the level usually sits, while a
    // logarithm shows it but makes everything look alike. The square root keeps it
    // visible and still tells rare from usual.
    constexpr int kFloorPercent = 18;
    for (int cell = 0; cell < cells; ++cell) {
      const std::uint32_t count = hits.at(static_cast<std::size_t>(cell));
      const int share = count == 0 ? 0
                                   : kFloorPercent + static_cast<int>(std::sqrt(static_cast<double>(count) /
                                                                                static_cast<double>(most)) *
                                                                      (kFullPercent - kFloorPercent));
      const int column = left_ + (cell * kCellWidth);
      fill(dc_, RECT{column, y_, std::min(column + kCellWidth, right_), y_ + height},
           blend(theme_.accent, theme_.track, share));
    }
    y_ += height;
  }

  // One bar per bucket. Heights are logarithmic: the counts span from a handful of
  // long delays to thousands of short ones, and it is the handful that matters.
  // A named value to mark on the histogram's axis.
  struct Marker {
    std::string_view name;
    std::uint32_t value_ms = 0;  // in the histogram's own units (ms for delays)
    std::string_view label;      // shown under the name; empty: the value as a whole number
  };

  // `edges` are the buckets' lower edges and `label` names an edge on the axis (or
  // returns nothing for an edge left unnamed). `recent`, if given, are the counts of
  // the values the marks were taken from, bucket by bucket: those are drawn solid and
  // what `counts` has beyond them faint - a chart whose bars cover more than its marks
  // (a window of minutes, marks of the last half minute) must show which bars the marks
  // speak for, or a bar to the right of "max" reads as a mistake.
  void histogram(std::span<const std::uint64_t> counts, std::span<const std::uint32_t> edges,
                 AxisLabel label_of, std::span<const Marker> markers, int chart_lines = kDefaultChartLines,
                 std::span<const std::uint64_t> recent = {}) {
    const int height = line_ * chart_lines;
    const int whole = (line_ * 2) + height + 2 + (markers.empty() ? line_ / 2 : marks_height());
    if (!shown(whole) || counts.empty()) {
      y_ += whole;
      return;
    }
    const int slot = std::max((right_ - left_) / static_cast<int>(counts.size()), kBarGap + 1);
    const auto recent_of = [recent](std::size_t index) {
      return index < recent.size() ? recent[index] : std::uint64_t{0};
    };
    // (A bucket can hold more recent values than the window does, just after the window
    // forgot a generation: the bar is as tall as the larger of the two.)
    const auto all_of = [counts, recent_of](std::size_t index) {
      return std::max(counts[index], recent_of(index));
    };
    std::uint64_t highest = 0;
    for (std::size_t index = 0; index < counts.size(); ++index) {
      highest = std::max(highest, all_of(index));
    }
    const double scale = highest > 0 ? std::log1p(static_cast<double>(highest)) : 1.0;
    const auto bar_of = [scale, height](std::uint64_t count) {
      return count == 0
                 ? 0
                 : std::max(2, static_cast<int>((std::log1p(static_cast<double>(count)) / scale) * height));
    };
    constexpr int kFaintShare = 38;
    const COLORREF faint = blend(theme_.accent, theme_.background, kFaintShare);
    const int floor = y_ + line_ + height;
    StackArena<kArenaBytes> arena;
    std::pmr::vector<std::uint64_t> totals(counts.size(), arena.resource());
    std::pmr::vector<int> bars(counts.size(), arena.resource());
    for (std::size_t index = 0; index < counts.size(); ++index) {
      const int column = left_ + (static_cast<int>(index) * slot);
      totals[index] = all_of(index);
      bars[index] = bar_of(totals[index]);
      const int solid = recent.empty() ? bars[index] : std::min(bar_of(recent_of(index)), bars[index]);
      fill(dc_, RECT{column, floor - bars[index], column + slot - kBarGap, floor - solid}, faint);
      fill(dc_, RECT{column, floor - solid, column + slot - kBarGap, floor}, theme_.accent);
    }
    bar_numbers(totals, bars, slot, floor);
    axis_names(counts.size(), slot, edges, label_of, floor);
    y_ += (line_ * 2) + height + 2;
    if (markers.empty()) {
      y_ += line_ / 2;  // without marks, nothing goes below the axis
    } else {
      marks_below(markers, edges, slot);
    }
  }

  // One of the series a bar is shared among: its counts by bucket, and its colour.
  struct Series {
    std::span<const std::uint64_t> counts;
    COLORREF colour = 0;
  };

  // The same bars - as tall as all their series' counts together, on the same
  // logarithmic height - each shared among the series by their counts, the first at
  // the bottom (chart_geometry.h split_bar: by share, and a series with a single
  // count in a bucket still has its pixel there). What kind of thing is where, in one
  // chart: a keyframe's size is not a predicted frame's, and one colour for all hid
  // which bars were which.
  void stacked_histogram(std::span<const Series> series, std::span<const std::uint32_t> edges,
                         AxisLabel label_of, int chart_lines = kDefaultChartLines) {
    const std::size_t buckets = edges.size();
    if (series.empty() || buckets == 0) {
      return;
    }
    const int height = line_ * chart_lines;
    const int whole = (line_ * 2) + height + 2 + (line_ / 2);
    if (!shown(whole)) {
      y_ += whole;
      return;
    }
    const int slot = std::max((right_ - left_) / static_cast<int>(buckets), kBarGap + 1);
    const auto count_of = [](const Series& one, std::size_t index) {
      return index < one.counts.size() ? one.counts[index] : std::uint64_t{0};
    };
    StackArena<kArenaBytes> arena;
    std::pmr::vector<std::uint64_t> totals(buckets, 0, arena.resource());
    for (const Series& one : series) {
      for (std::size_t index = 0; index < buckets; ++index) {
        totals[index] += count_of(one, index);
      }
    }
    const std::uint64_t highest = std::ranges::max(totals);
    const double scale = highest > 0 ? std::log1p(static_cast<double>(highest)) : 1.0;
    const int floor = y_ + line_ + height;
    std::pmr::vector<int> bars(buckets, 0, arena.resource());
    std::pmr::vector<std::uint64_t> shares(series.size(), arena.resource());
    for (std::size_t index = 0; index < buckets; ++index) {
      if (totals[index] == 0) {
        continue;
      }
      bars[index] =
          std::max(2, static_cast<int>((std::log1p(static_cast<double>(totals[index])) / scale) * height));
      for (std::size_t which = 0; which < series.size(); ++which) {
        shares[which] = count_of(series[which], index);
      }
      // (Each bar's parts from the arena too: a few ints a bar, given back with it.)
      const std::pmr::vector<int> parts = charts::split_bar(bars[index], shares, arena.resource());
      const int column = left_ + (static_cast<int>(index) * slot);
      int base = floor;
      for (std::size_t which = 0; which < series.size(); ++which) {
        fill(dc_, RECT{column, base - parts[which], column + slot - kBarGap, base}, series[which].colour);
        base -= parts[which];
      }
    }
    bar_numbers(totals, bars, slot, floor);
    axis_names(buckets, slot, edges, label_of, floor);
    y_ += whole;
  }

  // A row of named colours: what a chart's colours stand for.
  struct LegendEntry {
    std::string_view name;
    COLORREF colour = 0;
  };
  void legend(std::span<const LegendEntry> entries) {
    if (!shown(line_)) {
      y_ += line_ + (line_ / kRowGapDivisor);
      return;
    }
    const int square = std::max((line_ * 2) / 3, 4);
    int across = left_;
    SetTextColor(dc_, theme_.dim);
    for (const LegendEntry& entry : entries) {
      const int top = y_ + ((line_ - square) / 2);
      fill(dc_, RECT{across, top, across + square, top + square}, entry.colour);
      across += square + (square / 2);
      const WideLine name(entry.name);
      TextOutW(dc_, across, y_, name.data(), name.size());
      across += static_cast<int>(extent_of(dc_, name.view()).cx) + line_;
    }
    y_ += line_ + (line_ / kRowGapDivisor);
  }

  // The font of a chart's small print - the counts over its bars, its axis, its marks:
  // one point smaller than the page's (the bars are narrow). Made once a painting, at its
  // first use, and let go with the canvas: not the caller's to delete.
  [[nodiscard]] HFONT small_font() {
    if (small_font_ == nullptr) {
      small_font_ = font_under(1);
      HGDIOBJ normal = SelectObject(dc_, small_font_);
      TEXTMETRICW metrics{};
      GetTextMetricsW(dc_, &metrics);
      SelectObject(dc_, normal);
      small_line_ = static_cast<int>(metrics.tmHeight);
    }
    return small_font_;
  }
  // A line of the small print's height.
  [[nodiscard]] int small_line() {
    (void)small_font();
    return small_line_;
  }

  // The page's font `points` smaller: a new font, the caller's to delete.
  [[nodiscard]] HFONT font_under(int points) const {
    LOGFONTW smaller{};
    GetObjectW(theme_.font, sizeof(smaller), &smaller);
    constexpr int kPointsPerInch = 72;
    const int under = std::max(MulDiv(points, GetDeviceCaps(dc_, LOGPIXELSY), kPointsPerInch), 1);
    smaller.lfHeight += smaller.lfHeight < 0 ? under : -under;
    return CreateFontIndirectW(&smaller);
  }

  // Each bar's count over it, centred - where it is clear of the numbers already drawn,
  // the tallest bars' first (chart_geometry.h keep_clear): a number wider than its bar
  // reaches over its neighbours' if theirs are not in the way, and overlapping numbers
  // are worse than none. (Ten thousand and more are written short - "13k".)
  void bar_numbers(std::span<const std::uint64_t> totals, std::span<const int> bars, int slot, int floor) {
    StackArena<kArenaBytes> arena;
    std::pmr::vector<std::size_t> order(arena.resource());
    order.reserve(totals.size());
    for (std::size_t index = 0; index < totals.size(); ++index) {
      if (totals[index] != 0) {
        order.push_back(index);
      }
    }
    // The tallest first; of equal ones, the leftmost (a sort that needs no scratch).
    std::ranges::sort(order, [totals](std::size_t one, std::size_t other) {
      return totals[one] != totals[other] ? totals[one] > totals[other] : one < other;
    });
    HGDIOBJ normal_font = SelectObject(dc_, small_font());
    SetTextColor(dc_, theme_.dim);
    std::pmr::vector<charts::Box> boxes(order.size(), arena.resource());
    for (std::size_t place = 0; place < order.size(); ++place) {
      const std::size_t index = order[place];
      const WideText<kCountRoom> number(charts::compact_count(totals[index]));
      const SIZE extent = extent_of(dc_, number.view());
      const int width = static_cast<int>(extent.cx);
      const int middle = left_ + (static_cast<int>(index) * slot) + ((slot - kBarGap) / 2);
      const int start = std::clamp(middle - (width / 2), left_, std::max(right_ - width, left_));
      const int top = floor - bars[index] - static_cast<int>(extent.cy);
      // (A pixel of air either side: two numbers end to end read as one.)
      boxes[place] = {
          .left = start - 1, .top = top, .right = start + width + 1, .bottom = floor - bars[index]};
    }
    const std::pmr::vector<bool> clear = charts::keep_clear(boxes, arena.resource());
    for (std::size_t place = 0; place < order.size(); ++place) {
      if (clear[place]) {
        const WideText<kCountRoom> number(charts::compact_count(totals[order[place]]));
        TextOutW(dc_, boxes[place].left + 1, boxes[place].top, number.data(), number.size());
      }
    }
    SelectObject(dc_, normal_font);
  }

  // The axis's names under the bars, in the smaller font, and only where a name does
  // not run into the one before: a crowded axis keeps every other one rather than a
  // smear.
  void axis_names(std::size_t buckets, int slot, std::span<const std::uint32_t> edges, AxisLabel label_of,
                  int floor) {
    HGDIOBJ normal_font = SelectObject(dc_, small_font());
    SetTextColor(dc_, theme_.dim);
    int axis_free_from = left_ - margin_;
    for (std::size_t index = 0; index < buckets && index < edges.size(); ++index) {
      const int column = left_ + (static_cast<int>(index) * slot);
      const Line name = label_of(edges[index]);
      if (name.empty()) {
        continue;
      }
      const WideLine label(name);
      const SIZE extent = extent_of(dc_, label.view());
      // The first label is wider than its bar: end it where its bar ends, so it
      // grows into the margin and not over its neighbour.
      const int start = index == 0 ? column + slot - kBarGap - static_cast<int>(extent.cx) : column;
      if (start < axis_free_from) {
        continue;
      }
      TextOutW(dc_, start, floor + 2, label.data(), label.size());
      axis_free_from = start + static_cast<int>(extent.cx) + kBarGap + kBarGap;
    }
    SelectObject(dc_, normal_font);
  }

  // The histogram's marks, under its axis (`slot`: a bucket's width).
  void marks_below(std::span<const Marker> markers, std::span<const std::uint32_t> edges, int slot) {
    // Below the axis: a short tick exactly where each named value falls; then its name
    // and, under that, its value - in the smaller font. Values close together have
    // their ticks close together and their labels side by side (chart_geometry.h), a
    // line from each tick to its label: every mark keeps its words.
    HGDIOBJ normal_font = SelectObject(dc_, small_font());
    const auto value_of = [](const Marker& marker) {
      return marker.label.empty() ? Line("{}", marker.value_ms) : Line(marker.label);
    };
    StackArena<kArenaBytes> arena;
    std::pmr::vector<charts::Label> labels(markers.size(), arena.resource());
    for (std::size_t index = 0; index < markers.size(); ++index) {
      const Marker& marker = markers[index];
      const WideLine name(marker.name);
      const WideLine value(value_of(marker));
      labels[index] = {.tick = left_ + charts::axis_position(marker.value_ms, slot, edges),
                       .width = static_cast<int>(
                           std::max(extent_of(dc_, name.view()).cx, extent_of(dc_, value.view()).cx))};
    }
    const int row = small_line_;
    constexpr int kLabelGap = 6;
    const std::pmr::vector<std::optional<int>> starts =
        charts::place_labels(labels, left_ - margin_, right_, kLabelGap, arena.resource());
    const int tick = std::max(line_ / kStripDivisor, 3);
    const int lead = std::max(line_ / 2, tick);
    HPEN line_pen = CreatePen(PS_SOLID, 1, theme_.dim);
    HGDIOBJ normal_pen = SelectObject(dc_, line_pen);
    SetTextColor(dc_, theme_.text);
    for (std::size_t index = 0; index < markers.size(); ++index) {
      const int column = labels[index].tick;
      fill(dc_, RECT{column, y_, column + 1, y_ + tick}, theme_.text);
      const std::optional<int> placed = starts[index];
      if (!placed.has_value()) {
        continue;  // (no room for its words: the tick alone)
      }
      const int width = labels[index].width;
      const int start = placed.value_or(column);
      MoveToEx(dc_, column, y_ + tick, nullptr);
      LineTo(dc_, start + (width / 2), y_ + tick + lead);
      const WideLine name(markers[index].name);
      const WideLine value(value_of(markers[index]));
      TextOutW(dc_, start + ((width - static_cast<int>(extent_of(dc_, name.view()).cx)) / 2),
               y_ + tick + lead, name.data(), name.size());
      TextOutW(dc_, start + ((width - static_cast<int>(extent_of(dc_, value.view()).cx)) / 2),
               y_ + tick + lead + row, value.data(), value.size());
    }
    SelectObject(dc_, normal_pen);
    DeleteObject(line_pen);
    SelectObject(dc_, normal_font);
    y_ += marks_height();
  }

  // The axis names every other bucket or so - the 1-2-5 steps - and each unit once.
  [[nodiscard]] static Line delay_axis_label(std::uint32_t lower_edge_ms) {
    constexpr std::uint32_t kSecond = 1000;
    constexpr std::uint32_t kLast = 5000;
    constexpr std::array<std::uint32_t, 12> kNamed{1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 2000, 5000};
    if (lower_edge_ms == 0) {
      return {"<1ms"};
    }
    if (std::ranges::find(kNamed, lower_edge_ms) == kNamed.end()) {
      return {};
    }
    if (lower_edge_ms < kSecond) {
      return Line("{}", lower_edge_ms);
    }
    std::string_view unit;
    if (lower_edge_ms == kSecond) {
      unit = "s";
    } else if (lower_edge_ms == kLast) {
      unit = "+";
    }
    return Line("{}{}", lower_edge_ms / kSecond, unit);
  }

  // For drawing other things in the same rows (controls.h): the device context and
  // colours, a line's height, the row's left and right edges, where the next row goes.
  [[nodiscard]] HDC dc() const noexcept { return dc_; }
  [[nodiscard]] const Theme& theme() const noexcept { return theme_; }
  [[nodiscard]] int line() const noexcept { return line_; }
  [[nodiscard]] int left() const noexcept { return left_; }
  [[nodiscard]] int right() const noexcept { return right_; }
  [[nodiscard]] int top() const noexcept { return y_; }
  void advance(int pixels) noexcept { y_ += pixels; }
  // The labels' column (controls.h): this wide, in pixels - kLabelLines line heights unless a page
  // asks otherwise.
  [[nodiscard]] int labels() const noexcept { return labels_ > 0 ? labels_ : line_ * kLabelLines; }
  void set_labels(int pixels) noexcept { labels_ = pixels; }
  // Narrowed to [left, right) and back (controls side by side: controls.h's Pair), and back up to a
  // row already drawn in.
  void set_sides(int left, int right) noexcept {
    left_ = left;
    right_ = right;
  }
  void go_to(int top) noexcept { y_ = top; }
  static constexpr int kLabelLines = 8;

  // A path as boxes in a row, an arrow between each two (a picture's route, the steps of
  // a pipeline). The boxes go on to further rows where the page is too narrow.
  void flow(std::span<const std::string_view> boxes) {
    const int pad = line_ / 2;
    const int box_height = line_ + pad;
    int across = left_;
    for (std::size_t index = 0; index < boxes.size(); ++index) {
      const WideLine label(boxes[index]);
      const int width = static_cast<int>(extent_of(dc_, label.view()).cx) + (2 * pad);
      if (across != left_ && across + width > right_) {
        across = left_;
        y_ += box_height + (line_ / kRowGapDivisor);
      }
      fill(dc_, RECT{across, y_, across + width, y_ + box_height}, theme_.track);
      SetTextColor(dc_, theme_.text);
      const RECT inner{across + pad, y_ + (pad / 2), across + width - pad, y_ + (pad / 2) + line_};
      draw_line(dc_, label.data(), label.size(), inner, DT_SINGLELINE | DT_NOPREFIX);
      across += width;
      if (index + 1 < boxes.size()) {
        SetTextColor(dc_, theme_.dim);
        TextOutW(dc_, across + (pad / 2), y_ + (pad / 2), L">", 1);
        across += 2 * pad;
      }
    }
    y_ += box_height + (line_ / kRowGapDivisor);
  }
  void flow(std::initializer_list<std::string_view> boxes) {
    flow(std::span<const std::string_view>(boxes.begin(), boxes.size()));
  }

  // Parts of a whole as one bar - each part `value` of `full` wide, shaded in turn, the
  // rest of the track left empty (a frame's time and what each step takes of it) - and
  // under it a line for each part: its shade, its name, the caller's words for it and
  // its share of the whole.
  struct Part {
    std::string_view name;
    std::uint32_t value = 0;
    std::string_view words;
  };
  void parts(std::span<const Part> parts, std::uint32_t full) {
    constexpr int kPercent = 100;
    const int bar = line_ - (line_ / kRowGapDivisor);
    fill(dc_, RECT{left_, y_, right_, y_ + bar}, theme_.track);
    int across = left_;
    for (std::size_t index = 0; index < parts.size(); ++index) {
      const int wide_part =
          full == 0 ? 0
                    : MulDiv(static_cast<int>(parts[index].value), right_ - left_, static_cast<int>(full));
      const int end = std::min(across + std::max(wide_part, parts[index].value != 0 ? 1 : 0), right_);
      fill(dc_, RECT{across, y_, end, y_ + bar}, shade(index));
      across = end;
    }
    y_ += bar + (line_ / kRowGapDivisor);
    for (std::size_t index = 0; index < parts.size(); ++index) {
      if (shown(line_)) {
        const int swatch = line_ / 2;
        fill(dc_, RECT{left_, y_ + (line_ / 4), left_ + swatch, y_ + (line_ / 4) + swatch}, shade(index));
        const std::uint64_t percent =
            full == 0 ? 0 : (static_cast<std::uint64_t>(parts[index].value) * kPercent) / full;
        const Line share = percent == 0 && parts[index].value != 0 ? Line("<1%") : Line("{}%", percent);
        const WideLine words(say("{}  {}  {}", parts[index].name, parts[index].words, share));
        SetTextColor(dc_, theme_.text);
        const RECT row{left_ + line_, y_, right_, y_ + line_};
        draw_line(dc_, words.data(), words.size(), row, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
      }
      y_ += line_;
    }
    y_ += line_ / kRowGapDivisor;
  }

  // A stream's stages end to end on one scale, from what the device plays now at the left (Chromecast
  // page): each in a shade of its own, a tick across the bar at `setting_ms` (0: none) and a notch under
  // it at `marker_ms` (none: not shown) - then each name with its figure in seconds after its shade, and
  // the notch's `marker_words`, wrapped as the width needs. The scale reaches a quarter past the setting,
  // or a little past the stages or the marker: a stream short of its setting and one past it both show.
  struct Stage {
    std::string_view name;
    std::uint32_t ms = 0;
  };
  void stages(std::span<const Stage> stages, std::uint32_t setting_ms, std::optional<std::uint32_t> marker_ms,
              std::string_view marker_words) {
    constexpr std::uint64_t kScalePercent = 125;
    constexpr std::uint64_t kPercent = 100;
    std::uint64_t total = 0;
    for (const Stage& stage : stages) {
      total += stage.ms;
    }
    constexpr std::uint64_t kRoomPercent = 105;  // (a notch at the stages' end stays clear of the edge)
    const std::uint64_t furthest = std::max(total, std::uint64_t{marker_ms.value_or(0)});
    const std::uint64_t full = std::max({(std::uint64_t{setting_ms} * kScalePercent) / kPercent,
                                         (furthest * kRoomPercent) / kPercent, std::uint64_t{1}});
    const int bar = line_ - (line_ / kRowGapDivisor);
    const int notch = std::max(line_ / 3, 3);
    const auto width = static_cast<std::uint64_t>(right_ - left_);
    const auto x_of = [&](std::uint64_t ms) {
      return left_ + static_cast<int>((std::min(ms, full) * width) / full);
    };
    if (shown(bar + notch)) {
      fill(dc_, RECT{left_, y_, right_, y_ + bar}, theme_.track);
      std::uint64_t reached = 0;
      for (std::size_t index = 0; index < stages.size(); ++index) {
        const int from = x_of(reached);
        reached += stages[index].ms;
        const int to = std::max(x_of(reached), stages[index].ms != 0 ? from + 1 : from);
        fill(dc_, RECT{from, y_, std::min(to, right_), y_ + bar}, shade(index));
      }
      if (setting_ms != 0) {
        const int at = x_of(setting_ms);
        fill(dc_, RECT{at - 1, y_ - (notch / 2), at + 1, y_ + bar + (notch / 2)}, theme_.text);
      }
      if (marker_ms) {
        notch_at(x_of(*marker_ms), y_ + bar, notch);
      }
    }
    y_ += bar + notch;
    const std::optional<std::string_view> marker =
        marker_ms ? std::optional<std::string_view>(marker_words) : std::nullopt;
    const int height = stage_legend(stages, marker, notch, false);
    if (shown(height)) {
      SetTextColor(dc_, theme_.text);
      (void)stage_legend(stages, marker, notch, true);
    }
    y_ += height + (line_ / kRowGapDivisor);
  }

  // A second a column, newest at the right: each second's lowest in the accent up to its highest in a
  // quieter shade, on a scale to `floor` at least - and under it a tick for each second `marked`.
  template <typename Low, typename High, typename Marked>
  void ranges(std::size_t count, std::uint64_t floor, const Low& low, const High& high,
              const Marked& marked) {
    stacked(count, floor, low, [&](std::size_t ago) { return high(ago) - std::min(high(ago), low(ago)); });
    const int height = std::max(line_ / kStripDivisor, 2);
    if (shown(height)) {
      const Columns columns = columns_for(count);
      for (std::size_t ago = 0; ago < columns.shown; ++ago) {
        if (marked(ago)) {
          const int column = right_ - (columns.width * static_cast<int>(ago + 1));
          fill(dc_, RECT{column, y_, column + std::max(columns.width, 2), y_ + height}, theme_.text);
        }
      }
    }
    y_ += height + (line_ / 4);
  }

  // A row of a table: a name at the left, then the cells in columns of equal width,
  // each set against its column's right edge (figures line up).
  void row(std::string_view name, std::span<const std::string_view> cells, bool dim = false) {
    if (!shown(line_)) {
      y_ += line_;
      return;
    }
    constexpr int kNameShare = 2;  // of 5: the name's part of the row
    constexpr int kShares = 5;
    const int first = left_ + (((right_ - left_) * kNameShare) / kShares);
    const int column = (right_ - first) / std::max(static_cast<int>(cells.size()), 1);
    SetTextColor(dc_, dim ? theme_.dim : theme_.text);
    const WideLine label(name);
    const RECT name_area{left_, y_, first, y_ + line_};
    draw_line(dc_, label.data(), label.size(), name_area, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    for (std::size_t index = 0; index < cells.size(); ++index) {
      const WideLine cell(cells[index]);
      const int left = first + (static_cast<int>(index) * column);
      const RECT area{left, y_, left + column, y_ + line_};
      draw_line(dc_, cell.data(), cell.size(), area,
                DT_SINGLELINE | DT_NOPREFIX | DT_RIGHT | DT_END_ELLIPSIS);
    }
    y_ += line_;
  }
  void row(std::string_view name, std::initializer_list<std::string_view> cells, bool dim = false) {
    row(name, std::span<const std::string_view>(cells.begin(), cells.size()), dim);
  }

  // How far down the page the content has gone, margin included, from the top of the
  // area it was given: the content's height.
  [[nodiscard]] int height(const RECT& area) const noexcept {
    return (y_ + margin_) - static_cast<int>(area.top);
  }

  // One column per value (a second, usually), newest at the right. The scale goes up
  // to the largest value shown, and at least to `floor`, so that a quiet stretch
  // does not look dramatic.
  template <typename Series>
  void timeline(const Series& seconds, std::uint32_t floor = kDefaultFloor) {
    stacked(
        seconds.size(), floor,
        [&seconds](std::size_t ago) { return static_cast<std::uint64_t>(seconds.ago(ago)); },
        [](std::size_t) { return std::uint64_t{0}; });
  }

  // Two values per column, one on top of the other: `lower(ago)` in the accent colour
  // and `upper(ago)` above it in a quieter one. `count` columns, newest at the right.
  template <typename Lower, typename Upper>
  void stacked(std::size_t count, std::uint64_t floor, const Lower& lower, const Upper& upper) {
    constexpr int kUpperShare = 45;
    const int height = line_ * kTimelineLines;
    if (!shown(height)) {
      y_ += height + (line_ / 4);
      return;
    }
    const RECT area{left_, y_, right_, y_ + height};
    fill(dc_, area, theme_.track);
    const Columns columns = columns_for(count);
    const int column_width = columns.width;
    const std::size_t shown_columns = columns.shown;
    std::uint64_t highest = std::max<std::uint64_t>(floor, 1);
    for (std::size_t ago = 0; ago < shown_columns; ++ago) {
      highest = std::max(highest, lower(ago) + upper(ago));
    }
    const COLORREF quieter = blend(theme_.text, theme_.background, kUpperShare);
    for (std::size_t ago = 0; ago < shown_columns; ++ago) {
      const int column = right_ - (column_width * static_cast<int>(ago + 1));
      const auto below = static_cast<int>((lower(ago) * static_cast<std::uint64_t>(height)) / highest);
      const auto above =
          static_cast<int>(((lower(ago) + upper(ago)) * static_cast<std::uint64_t>(height)) / highest);
      fill(dc_, RECT{column, area.bottom - above, column + column_width, area.bottom - below}, quieter);
      fill(dc_, RECT{column, area.bottom - std::max(below, 1), column + column_width, area.bottom},
           theme_.accent);
    }
    y_ += height + (line_ / 4);
  }

  // A heat map: one row per counter, one column per step of time (newest at the
  // right), each cell as bright as its count compared with the largest. Brightness
  // follows the square root, like the history strips, so that rare values show.
  // `first_row` leaves out rows above it (ones that never hold anything).
  template <typename Grid>
  void heat_map(const Grid& grid, std::span<const std::string_view> row_names, std::size_t first_row = 0) {
    constexpr int kFloorPercent = 18;
    constexpr int kFullPercent = 100;
    const int row_height = std::max(line_, 2);  // each row as tall as its name
    const int whole = (static_cast<int>(Grid::kRows - first_row) * row_height) + (line_ / 4);
    if (!shown(whole)) {
      y_ += whole;
      return;
    }
    int names_width = 0;
    for (const std::string_view name : row_names) {
      names_width = std::max(names_width, static_cast<int>(extent_of(dc_, WideLine(name).view()).cx));
    }
    const int cells_left = left_ + names_width + (line_ / 2);
    const int width = right_ - cells_left;
    const int column_width = std::max(1, width / static_cast<int>(Grid::kColumns));
    const std::size_t shown_columns =
        std::min(grid.columns(), static_cast<std::size_t>(std::max(width / column_width, 0)));
    const std::uint32_t most = std::max<std::uint32_t>(grid.largest(), 1);
    SetTextColor(dc_, theme_.dim);
    for (std::size_t row = first_row; row < Grid::kRows; ++row) {
      const int top = y_ + (static_cast<int>(row - first_row) * row_height);
      if (row < row_names.size() && !row_names[row].empty()) {
        const WideLine text(row_names[row]);
        const RECT place{left_, top - (line_ / 4), cells_left, top + row_height + (line_ / 4)};
        draw_line(dc_, text.data(), text.size(), place, DT_SINGLELINE | DT_NOPREFIX | DT_VCENTER);
      }
      fill(dc_, RECT{cells_left, top, right_, top + row_height - 1}, theme_.track);
      for (std::size_t ago = 0; ago < shown_columns; ++ago) {
        const std::uint32_t count = grid.ago(ago).at(row);
        if (count == 0) {
          continue;
        }
        const int share = kFloorPercent +
                          static_cast<int>(std::sqrt(static_cast<double>(count) / static_cast<double>(most)) *
                                           (kFullPercent - kFloorPercent));
        const int column = right_ - (column_width * static_cast<int>(ago + 1));
        fill(dc_, RECT{column, top, column + column_width, top + row_height - 1},
             blend(theme_.accent, theme_.track, share));
      }
    }
    y_ += whole;
  }

  // Axis names for other scales. Each names its scale's lower edges; the last one
  // gets a "+": it holds everything above.
  [[nodiscard]] static Line micros_axis_label(std::uint32_t lower_edge_us) {
    constexpr std::uint32_t kMicrosPerMilli = 1000;
    if (lower_edge_us == 0) {
      return {};  // the first bar starts at nothing: its neighbour's label says enough
    }
    if (lower_edge_us < kMicrosPerMilli) {
      return Line(".{}", (lower_edge_us * 100) / kMicrosPerMilli);
    }
    return Line("{}", lower_edge_us / kMicrosPerMilli);
  }
  // A size's axis: 0, and the whole kilobytes that are powers of two ("1k", "2k", "4k");
  // the edges between them (512, 1.5k, 3k, ...) have their bars and no name.
  [[nodiscard]] static Line bytes_axis_label(std::uint32_t lower_edge) {
    constexpr std::uint32_t kKilo = 1024;
    if (lower_edge == 0) {
      return {"0"};
    }
    if (lower_edge < kKilo || !std::has_single_bit(lower_edge)) {
      return {};
    }
    return Line("{}k", lower_edge / kKilo);
  }
  [[nodiscard]] static Line tenths_axis_label(std::uint32_t lower_edge_tenths) {
    constexpr std::uint32_t kTenths = 10;
    return lower_edge_tenths % kTenths == 0
               ? Line("{}", lower_edge_tenths / kTenths)
               : Line("{:.1f}", static_cast<double>(lower_edge_tenths) / kTenths);
  }

 private:
  [[nodiscard]] static int line_height(HDC dc) {
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    return static_cast<int>(metrics.tmHeight + metrics.tmExternalLeading);
  }

  // How tall a histogram's marks are under its axis: a tick, the lead to the words, the
  // name and the value in the small print, and some air.
  [[nodiscard]] int marks_height() {
    const int tick = std::max(line_ / kStripDivisor, 3);
    const int lead = std::max(line_ / 2, tick);
    return tick + lead + (small_line() * 2) + (line_ / 4);
  }

  // A timeline's columns (stacked, ranges): as wide as the space allows, at least a pixel each.
  struct Columns {
    int width = 1;
    std::size_t shown = 0;
  };
  [[nodiscard]] Columns columns_for(std::size_t count) const noexcept {
    const int width = right_ - left_;
    const int column_width =
        std::max(1, count == 0 ? 1 : width / static_cast<int>(std::max<std::size_t>(count, 1)));
    return {.width = column_width,
            .shown = std::min(count, static_cast<std::size_t>(std::max(width / column_width, 0)))};
  }

  // stages()' legend from where the next row goes: each name after its shade, the marker's words after a
  // notch `notch` tall, wrapped where the next would run past the edge. Laid out once to count the lines
  // (`draw` false), again to draw them. Its height.
  int stage_legend(std::span<const Stage> stages, std::optional<std::string_view> marker, int notch,
                   bool draw) {
    constexpr double kMillisPerSecond = 1000.0;
    const int swatch = line_ / 2;
    int across = left_;
    int down = y_;
    // One name: after the shade of the stage `of`, or with none after the notch.
    const auto place = [&](const WideLine& words, std::optional<std::size_t> of) {
      SIZE extent{};
      GetTextExtentPoint32W(dc_, words.data(), words.size(), &extent);
      const int item_width = swatch + (swatch / 2) + static_cast<int>(extent.cx);
      if (across > left_ && across + item_width > right_) {
        across = left_;
        down += line_;
      }
      if (draw) {
        const int top = down + (line_ / 4);
        if (of) {
          fill(dc_, RECT{across, top, across + swatch, top + swatch}, shade(*of));
        } else {
          notch_at(across + (swatch / 2), top, notch);
        }
        const RECT row{across + swatch + (swatch / 2), down, right_, down + line_};
        draw_line(dc_, words.data(), words.size(), row, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
      }
      across += item_width + line_;
    };
    for (std::size_t index = 0; index < stages.size(); ++index) {
      place(WideLine(say("{} {:.1f} s", stages[index].name,
                         static_cast<double>(stages[index].ms) / kMillisPerSecond)),
            index);
    }
    if (marker) {
      place(WideLine(*marker), std::nullopt);
    }
    return down + line_ - y_;
  }

  // A notch pointing up to (`at`, `top`), `rows` tall: a pixel wide at its point, a pixel wider each row.
  void notch_at(int at, int top, int rows) {
    for (int row = 0; row < rows; ++row) {
      fill(dc_, RECT{at - row, top + row, at + row + 1, top + row + 1}, theme_.text);
    }
  }

  // The shade of the nth part of a bar: the accent, weaker in turn, then round again.
  [[nodiscard]] COLORREF shade(std::size_t index) const noexcept {
    constexpr std::array<int, 5> kShares{100, 62, 36, 80, 48};
    return blend(theme_.accent, theme_.track, kShares.at(index % kShares.size()));
  }

  static constexpr int kMinWidthLines = 20;
  static constexpr int kRowGapDivisor = 4;
  static constexpr int kTimelineLines = 2;
  static constexpr int kBarGap = 2;
  static constexpr int kStripDivisor = 4;
  static constexpr std::uint32_t kDefaultFloor = 100;
  // A chart's working lists: a few hundred buckets' worth (more goes on to the heap).
  static constexpr std::size_t kArenaBytes = 8192;
  static constexpr std::size_t kCountRoom = 24;

  HDC dc_;
  const Theme& theme_;  // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): lives for one paint
  int line_ = 0;
  int margin_ = 0;
  int left_ = 0;
  int right_ = 0;
  int y_ = 0;
  int labels_ = 0;              // (none: kLabelLines line heights)
  RECT clip_{};                 // what is being painted, in the drawing's pixels
  HFONT small_font_ = nullptr;  // (small_font)
  int small_line_ = 0;
};

}  // namespace foc
