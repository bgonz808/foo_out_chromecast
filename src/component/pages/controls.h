// Controls painted in the pages' own style (charts.h): a row of choices, a switch, a
// value with a step down and a step up. Each is a labelled row and returns where its
// parts were drawn, for the page to answer clicks there. Painted in the theme's
// colours, so they follow dark mode like everything else on the pages.
#pragma once

#include <SDK/foobar2000.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "charts.h"

namespace foc::controls {

inline constexpr int kLabelLines = 8;  // the labels' column, in line heights
inline constexpr int kGap = 4;         // between pills, in pixels

[[nodiscard]] inline SIZE text_size(HDC dc, std::wstring_view text) {
  SIZE extent{};
  GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &extent);
  return extent;
}

// A row's height: a line and a third, for the pills' padding.
[[nodiscard]] inline int row_height(const Canvas& canvas) {
  return canvas.line() + (canvas.line() / 3);
}

// One pill: filled with the accent when chosen; its text dim when the row is not in use.
inline void pill(const Canvas& canvas, const RECT& place, std::wstring_view text, bool chosen, bool enabled) {
  const Theme& theme = canvas.theme();
  fill(canvas.dc(), place, chosen && enabled ? theme.accent : theme.track);
  if (chosen && enabled) {
    SetTextColor(canvas.dc(), theme.background);
  } else {
    SetTextColor(canvas.dc(), enabled ? theme.text : theme.dim);
  }
  const RECT inner = place;
  draw_line(canvas.dc(), text.data(), static_cast<int>(text.size()), inner,
            DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
}

// The row's name in the labels' column.
inline void label(const Canvas& canvas, std::string_view name, bool enabled) {
  const WideLine text(name);
  SetTextColor(canvas.dc(), enabled ? canvas.theme().text : canvas.theme().dim);
  const RECT place{canvas.left(), canvas.top(), canvas.left() + (canvas.line() * kLabelLines),
                   canvas.top() + row_height(canvas)};
  draw_line(canvas.dc(), text.data(), text.size(), place,
            DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
}

// Pills for `options` after the label, `chosen` filled (none if it is past the end).
// Each option's place is handed to `placed` (index, place) as it is drawn.
template <typename Placed>
void choices(Canvas& canvas, std::string_view name, std::span<const std::string_view> options,
             std::size_t chosen, bool enabled, const Placed& placed) {
  label(canvas, name, enabled);
  const int padding = canvas.line() / 2;
  int left = canvas.left() + (canvas.line() * kLabelLines);
  for (std::size_t index = 0; index < options.size(); ++index) {
    const WideLine text(options[index]);
    const int width = static_cast<int>(text_size(canvas.dc(), text.view()).cx) + (padding * 2);
    const RECT place{left, canvas.top(), left + width, canvas.top() + row_height(canvas)};
    pill(canvas, place, text.view(), index == chosen, enabled);
    placed(index, place);
    left += width + kGap;
  }
  canvas.advance(row_height(canvas) + kGap);
}

// Pills for `options` after the label, each a switch of its own: filled while its bit of `on`
// is set. Each option's place is handed to `placed` (index, place) as it is drawn.
template <typename Placed>
void switches(Canvas& canvas, std::string_view name, std::span<const std::string_view> options,
              std::uint32_t on, bool enabled, const Placed& placed) {
  label(canvas, name, enabled);
  const int padding = canvas.line() / 2;
  int left = canvas.left() + (canvas.line() * kLabelLines);
  for (std::size_t index = 0; index < options.size(); ++index) {
    const WideLine text(options[index]);
    const int width = static_cast<int>(text_size(canvas.dc(), text.view()).cx) + (padding * 2);
    const RECT place{left, canvas.top(), left + width, canvas.top() + row_height(canvas)};
    pill(canvas, place, text.view(), ((on >> index) & 1U) != 0, enabled);
    placed(index, place);
    left += width + kGap;
  }
  canvas.advance(row_height(canvas) + kGap);
}

// A switch: a box (filled when on) and its text after the label. Returns its place.
// Out of use (`enabled` false): dim, the box unfilled.
inline RECT toggle(Canvas& canvas, std::string_view name, std::string_view text, bool on,
                   bool enabled = true) {
  label(canvas, name, enabled);
  const int box = canvas.line() * 3 / 4;
  const int left = canvas.left() + (canvas.line() * kLabelLines);
  const int middle = canvas.top() + (row_height(canvas) / 2);
  const RECT square{left, middle - (box / 2), left + box, middle - (box / 2) + box};
  fill(canvas.dc(), square, on && enabled ? canvas.theme().accent : canvas.theme().track);
  const WideLine words(text);
  SetTextColor(canvas.dc(), enabled ? canvas.theme().text : canvas.theme().dim);
  const RECT place{left + box + (canvas.line() / 2), canvas.top(), canvas.right(),
                   canvas.top() + row_height(canvas)};
  draw_line(canvas.dc(), words.data(), words.size(), place,
            DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
  const int text_end =
      static_cast<int>(place.left) + static_cast<int>(text_size(canvas.dc(), words.view()).cx);
  canvas.advance(row_height(canvas) + kGap);
  return RECT{left, place.top, std::min(text_end, canvas.right()), place.bottom};
}

// A value with a step down (-) before it and a step up (+) after it. Returns the
// places of the step down, the value, and the step up. `value_width`: the value's box at
// least this wide - one width for a column of steppers, so their buttons line up.
inline std::array<RECT, 3> stepper(Canvas& canvas, std::string_view name, std::string_view value,
                                   bool enabled, int value_width = 0) {
  label(canvas, name, enabled);
  const int button = row_height(canvas);
  const int left = canvas.left() + (canvas.line() * kLabelLines);
  const WideLine text(value);
  const int width =
      std::max(static_cast<int>(text_size(canvas.dc(), text.view()).cx) + canvas.line(), value_width);
  const RECT down{left, canvas.top(), left + button, canvas.top() + button};
  const RECT shown{down.right + kGap, down.top, down.right + kGap + width, down.bottom};
  const RECT up{shown.right + kGap, down.top, shown.right + kGap + button, down.bottom};
  pill(canvas, down, L"\u2212", false, enabled);
  pill(canvas, up, L"+", false, enabled);
  SetTextColor(canvas.dc(), enabled ? canvas.theme().text : canvas.theme().dim);
  const RECT inner = shown;
  draw_line(canvas.dc(), text.data(), text.size(), inner,
            DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
  canvas.advance(button + kGap);
  return {down, shown, up};
}

// A quieter line under a row, indented to the controls.
inline void note(Canvas& canvas, std::string_view text) {
  const WideLine words(text);
  SetTextColor(canvas.dc(), canvas.theme().dim);
  const RECT place{canvas.left() + (canvas.line() * kLabelLines), canvas.top(), canvas.right(),
                   canvas.top() + canvas.line()};
  draw_line(canvas.dc(), words.data(), words.size(), place, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
  canvas.advance(canvas.line() + kGap);
}

}  // namespace foc::controls
