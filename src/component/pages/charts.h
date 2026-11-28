// The drawing shared by the pages that show statistics: foobar2000's colours and
// font, and a Canvas that lays rows out top to bottom - text, level bars with their
// history strips, histograms with named marks, timelines. Everything is painted by
// hand in the theme's colours, so the pages follow dark mode without themed controls.
//
// The charts read the shared statistics primitives: RollingCounts' counts for
// histograms, RollingSeries for histories and timelines.
#pragma once

#include <SDK/foobar2000.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/attributes.h"

namespace foc {

inline std::wstring wide(std::string_view text) {
  if (text.empty()) {
    return {};
  }
  const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(static_cast<std::size_t>(std::max(length, 0)), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length);
  return out;
}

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

// Draws the page top to bottom, keeping track of where the next row goes.
class Canvas {
 public:
  Canvas(HDC dc FOC_LIFETIMEBOUND, const RECT& client, const Theme& theme FOC_LIFETIMEBOUND)
      : dc_(dc),
        theme_(theme),
        line_(line_height(dc)),
        margin_(line_),
        left_(static_cast<int>(client.left) + margin_),
        right_(std::max(static_cast<int>(client.right) - margin_, left_ + (line_ * kMinWidthLines))),
        y_(static_cast<int>(client.top) + margin_) {
    SetBkMode(dc_, TRANSPARENT);
  }

  void text(std::string_view content, bool dim = false) {
    const std::wstring wide_text = wide(content);
    SetTextColor(dc_, dim ? theme_.dim : theme_.text);
    // Clipped to the page width, with an ellipsis, rather than running off the edge.
    RECT row{left_, y_, right_, y_ + line_};
    DrawTextW(dc_, wide_text.c_str(), static_cast<int>(wide_text.size()), &row,
              DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    y_ += line_ + (line_ / kRowGapDivisor);
  }

  void heading(std::string_view content) {
    y_ += line_ / 2;
    text(content, true);
  }

  // A labelled level: a track `full` wide, filled up to `value`.
  template <typename Series>
  void level(std::string_view label, std::uint32_t value, std::uint32_t full, const Series& history) {
    text(std::format("{}: {} ms", label, value));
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
    const int cells = std::max((right_ - left_) / kCellWidth, 1);
    std::vector<std::uint32_t> hits(static_cast<std::size_t>(cells), 0);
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
    std::uint32_t value_ms = 0;
  };

  // `edges` are the buckets' lower edges and `label` names an edge on the axis (or
  // returns nothing for an edge left unnamed).
  void histogram(std::span<const std::uint64_t> counts, std::span<const std::uint32_t> edges,
                 std::string (*label_of)(std::uint32_t), std::span<const Marker> markers) {
    const int height = line_ * kChartLines;
    const int slot = std::max((right_ - left_) / static_cast<int>(counts.size()), kBarGap + 1);
    const std::uint64_t highest = std::ranges::max(counts);
    const double scale = highest > 0 ? std::log1p(static_cast<double>(highest)) : 1.0;
    SetTextColor(dc_, theme_.dim);
    // The counts are drawn one point smaller than the rest: the bars are narrow.
    LOGFONTW smaller{};
    GetObjectW(theme_.font, sizeof(smaller), &smaller);
    constexpr int kPointsPerInch = 72;
    const int one_point = std::max(MulDiv(1, GetDeviceCaps(dc_, LOGPIXELSY), kPointsPerInch), 1);
    smaller.lfHeight += smaller.lfHeight < 0 ? one_point : -one_point;
    HFONT count_font = CreateFontIndirectW(&smaller);
    HGDIOBJ normal_font = SelectObject(dc_, count_font);
    for (std::size_t index = 0; index < counts.size(); ++index) {
      const int column = left_ + (static_cast<int>(index) * slot);
      const std::uint64_t count = counts[index];
      const int bar =
          count == 0
              ? 0
              : std::max(2, static_cast<int>((std::log1p(static_cast<double>(count)) / scale) * height));
      fill(dc_, RECT{column, y_ + line_ + height - bar, column + slot - kBarGap, y_ + line_ + height},
           theme_.accent);
      if (count != 0) {
        // Only where the number fits its bar: overlapping numbers are worse than none.
        const std::wstring number = std::to_wstring(count);
        SIZE extent{};
        GetTextExtentPoint32W(dc_, number.c_str(), static_cast<int>(number.size()), &extent);
        if (extent.cx <= slot) {
          TextOutW(dc_, column, y_ + line_ + height - bar - static_cast<int>(extent.cy), number.c_str(),
                   static_cast<int>(number.size()));
        }
      }
    }
    SelectObject(dc_, normal_font);
    for (std::size_t index = 0; index < counts.size(); ++index) {
      const int column = left_ + (static_cast<int>(index) * slot);
      const std::wstring label = wide(label_of(edges[index]));
      SIZE extent{};
      GetTextExtentPoint32W(dc_, label.c_str(), static_cast<int>(label.size()), &extent);
      // The first label is wider than its bar: end it where its bar ends, so it
      // grows into the margin and not over its neighbour.
      const int start = index == 0 ? column + slot - kBarGap - static_cast<int>(extent.cx) : column;
      TextOutW(dc_, start, y_ + line_ + height + 2, label.c_str(), static_cast<int>(label.size()));
    }
    y_ += (line_ * 2) + height + 2;
    // Below the axis: a tick where each named value falls, with its name and, under
    // that, its value in ms - both in the smaller font, and only where there is room.
    const int tick = std::max(line_ / kStripDivisor, 2);
    int free_from = left_ - margin_;
    int row = line_;
    SetTextColor(dc_, theme_.text);
    SelectObject(dc_, count_font);
    for (const Marker& marker : markers) {
      const int column = left_ + axis_position(marker.value_ms, slot, edges);
      fill(dc_, RECT{column, y_, column + 1, y_ + tick}, theme_.text);
      const std::wstring name = wide(marker.name);
      const std::wstring value = std::to_wstring(marker.value_ms);
      SIZE name_extent{};
      SIZE value_extent{};
      GetTextExtentPoint32W(dc_, name.c_str(), static_cast<int>(name.size()), &name_extent);
      GetTextExtentPoint32W(dc_, value.c_str(), static_cast<int>(value.size()), &value_extent);
      const int width = static_cast<int>(std::max(name_extent.cx, value_extent.cx));
      row = static_cast<int>(name_extent.cy);
      const int start = std::clamp(column - (width / 2), left_ - margin_, std::max(right_ - width, left_));
      if (start >= free_from) {
        TextOutW(dc_, start + ((width - static_cast<int>(name_extent.cx)) / 2), y_ + tick, name.c_str(),
                 static_cast<int>(name.size()));
        TextOutW(dc_, start + ((width - static_cast<int>(value_extent.cx)) / 2), y_ + tick + row,
                 value.c_str(), static_cast<int>(value.size()));
        free_from = start + width + kBarGap + kBarGap;
      }
    }
    SelectObject(dc_, normal_font);
    DeleteObject(count_font);
    y_ += tick + (row * 2) + (line_ / 4);
  }

  // Where a delay falls along the histogram's axis, in pixels from its left edge:
  // its bucket, and how far through that bucket it is.
  [[nodiscard]] static int axis_position(std::uint32_t value_ms, int slot,
                                         std::span<const std::uint32_t> edges) {
    const auto above = std::ranges::upper_bound(edges, value_ms);
    const auto bucket = static_cast<std::size_t>(above - edges.begin()) - 1;
    const std::uint32_t low = edges[bucket];
    // The last bucket has no upper edge; treat it as one more doubling.
    const std::uint32_t high = bucket + 1 < edges.size() ? edges[bucket + 1] : low * 2;
    const std::uint32_t within = std::min(value_ms, high) - low;
    return (static_cast<int>(bucket) * slot) +
           static_cast<int>((static_cast<std::uint64_t>(within) * static_cast<std::uint64_t>(slot)) /
                            (high - low));
  }

  // The axis names every other bucket or so - the 1-2-5 steps - and each unit once.
  [[nodiscard]] static std::string delay_axis_label(std::uint32_t lower_edge_ms) {
    constexpr std::uint32_t kSecond = 1000;
    constexpr std::uint32_t kLast = 5000;
    constexpr std::array<std::uint32_t, 12> kNamed{1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 2000, 5000};
    if (lower_edge_ms == 0) {
      return "<1ms";
    }
    if (std::ranges::find(kNamed, lower_edge_ms) == kNamed.end()) {
      return {};
    }
    if (lower_edge_ms < kSecond) {
      return std::to_string(lower_edge_ms);
    }
    std::string label = std::to_string(lower_edge_ms / kSecond);
    if (lower_edge_ms == kSecond) {
      label += 's';
    } else if (lower_edge_ms == kLast) {
      label += '+';
    }
    return label;
  }

  // How far down the page the content has gone, margin included, from the top of the
  // area it was given: the content's height.
  [[nodiscard]] int height(const RECT& area) const noexcept {
    return (y_ + margin_) - static_cast<int>(area.top);
  }

  // One column per second, newest at the right.
  template <typename Series>
  void timeline(const Series& seconds) {
    constexpr std::uint16_t kFloorMs = 100;  // so an idle link does not look dramatic
    const int height = line_ * kTimelineLines;
    const RECT area{left_, y_, right_, y_ + height};
    fill(dc_, area, theme_.track);
    const int width = right_ - left_;
    const std::uint16_t highest = std::max(kFloorMs, seconds.largest());
    const std::size_t shown = std::min(seconds.size(), static_cast<std::size_t>(std::max(width, 0)));
    for (std::size_t ago = 0; ago < shown; ++ago) {
      const int column = right_ - 1 - static_cast<int>(ago);
      const int bar = (static_cast<int>(seconds.ago(ago)) * height) / highest;
      fill(dc_, RECT{column, area.bottom - std::max(bar, 1), column + 1, area.bottom}, theme_.accent);
    }
    y_ += height + (line_ / 4);
  }

 private:
  [[nodiscard]] static int line_height(HDC dc) {
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    return static_cast<int>(metrics.tmHeight + metrics.tmExternalLeading);
  }

  static constexpr int kMinWidthLines = 20;
  static constexpr int kRowGapDivisor = 4;
  static constexpr int kChartLines = 4;
  static constexpr int kTimelineLines = 2;
  static constexpr int kBarGap = 2;
  static constexpr int kStripDivisor = 4;

  HDC dc_;
  const Theme& theme_;  // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): lives for one paint
  int line_ = 0;
  int margin_ = 0;
  int left_ = 0;
  int right_ = 0;
  int y_ = 0;
};

}  // namespace foc
