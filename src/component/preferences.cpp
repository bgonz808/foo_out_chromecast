// Preferences > Playback > Output > Chromecast: a live view of the output - what the
// device is doing, how full the buffers are, and how delivery to the device has
// been going. Read-only for now; the settings themselves are still under Advanced.
//
// The page is one window that paints everything itself, in foobar2000's colours and
// font, so it follows dark mode without themed controls. It repaints once a second
// and only exists while the page is open.
#include <SDK/foobar2000.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include "core/attributes.h"
#include "status.h"

namespace foc {
namespace {

constexpr GUID kPageGuid = {0x6f0c3a52, 0x1b7e, 0x4d0a, {0x9c, 0x41, 0x5e, 0x2f, 0x86, 0x0b, 0x7d, 0x13}};
constexpr const wchar_t* kWindowClass = L"foo_out_chromecast.status";
constexpr UINT_PTR kRefreshTimer = 1;
constexpr UINT kRefreshMs = 1000;

std::wstring wide(std::string_view text) {
  if (text.empty()) {
    return {};
  }
  const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(static_cast<std::size_t>(std::max(length, 0)), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length);
  return out;
}

COLORREF blend(COLORREF first, COLORREF second, int share_of_first_percent) {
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

Theme current_theme() {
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

void fill(HDC dc, const RECT& area, COLORREF colour) {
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
  void level(std::string_view label, std::uint32_t value, std::uint32_t full) {
    text(std::format("{}: {} ms", label, value));
    const RECT track{left_, y_, right_, y_ + (line_ / 2)};
    fill(dc_, track, theme_.track);
    if (full > 0) {
      const auto width = static_cast<LONG>(
          (static_cast<std::int64_t>(track.right - track.left) * std::min(value, full)) / full);
      fill(dc_, RECT{track.left, track.top, track.left + width, track.bottom}, theme_.accent);
    }
    y_ += line_;
  }

  // One bar per bucket. Heights are logarithmic: the counts span from a handful of
  // long delays to thousands of short ones, and it is the handful that matters.
  void histogram(const DelayHistogram::Counts& counts) {
    const int height = line_ * kChartLines;
    const int slot = std::max((right_ - left_) / static_cast<int>(counts.size()), kBarGap + 1);
    const std::uint64_t highest = std::ranges::max(counts);
    const double scale = highest > 0 ? std::log1p(static_cast<double>(highest)) : 1.0;
    SetTextColor(dc_, theme_.dim);
    for (std::size_t index = 0; index < counts.size(); ++index) {
      const int column = left_ + (static_cast<int>(index) * slot);
      const std::uint64_t count = counts.at(index);
      const int bar =
          count == 0
              ? 0
              : std::max(2, static_cast<int>((std::log1p(static_cast<double>(count)) / scale) * height));
      fill(dc_, RECT{column, y_ + line_ + height - bar, column + slot - kBarGap, y_ + line_ + height},
           theme_.accent);
      if (count != 0) {
        // Only where the number fits its bar: the bars are narrow, and overlapping
        // numbers are worse than none.
        const std::wstring number = std::to_wstring(count);
        SIZE extent{};
        GetTextExtentPoint32W(dc_, number.c_str(), static_cast<int>(number.size()), &extent);
        if (extent.cx <= slot) {
          TextOutW(dc_, column, y_ + line_ + height - bar - line_, number.c_str(),
                   static_cast<int>(number.size()));
        }
      }
      const std::wstring label = wide(axis_label(DelayHistogram::kLowerEdgesMs.at(index)));
      TextOutW(dc_, column, y_ + line_ + height + 2, label.c_str(), static_cast<int>(label.size()));
    }
    y_ += (line_ * 2) + height + (line_ / 2);
  }

  // The axis names every other bucket or so - the 1-2-5 steps - and each unit once.
  [[nodiscard]] static std::string axis_label(std::uint32_t lower_edge_ms) {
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

  // One column per second, newest at the right.
  void timeline(const std::vector<std::uint16_t>& seconds) {
    constexpr std::uint16_t kFloorMs = 100;  // so an idle link does not look dramatic
    const int height = line_ * kTimelineLines;
    const RECT area{left_, y_, right_, y_ + height};
    fill(dc_, area, theme_.track);
    const int width = right_ - left_;
    const std::uint16_t highest = std::max(kFloorMs, seconds.empty() ? kFloorMs : std::ranges::max(seconds));
    const auto first = seconds.size() > static_cast<std::size_t>(width)
                           ? seconds.size() - static_cast<std::size_t>(width)
                           : 0;
    for (std::size_t index = first; index < seconds.size(); ++index) {
      const int column = right_ - static_cast<int>(seconds.size() - index);
      const int bar = (static_cast<int>(seconds.at(index)) * height) / highest;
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

  HDC dc_;
  const Theme& theme_;  // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): lives for one paint
  int line_ = 0;
  int margin_ = 0;
  int left_ = 0;
  int right_ = 0;
  int y_ = 0;
};

void draw(HDC dc, const RECT& client) {
  const Theme theme = current_theme();
  fill(dc, client, theme.background);
  HGDIOBJ old_font = SelectObject(dc, theme.font);
  const StatusSnapshot status = StatusBoard::instance().snapshot();
  Canvas canvas(dc, client, theme);
  if (status.device.empty()) {
    canvas.text("Nothing has played through the Chromecast output yet.");
    canvas.text("Start playback to a Chromecast device and this page shows it live.", true);
    SelectObject(dc, old_font);
    return;
  }
  canvas.text(std::format("{}: {}", status.device, status.state));
  canvas.text(
      std::format("{} Hz, {}-bit    send interval {} ms    foobar2000 buffer {} ms", status.sample_rate,
                  status.bits_per_sample, status.send_interval_ms, status.buffer_ms),
      true);
  canvas.heading("Buffers");
  canvas.text(status.lead_ms == status.lead_configured_ms
                  ? std::format("Device buffer lead: {} ms", status.lead_ms)
                  : std::format("Device buffer lead: {} ms (configured {} ms, deepened for this link)",
                                status.lead_ms, status.lead_configured_ms));
  canvas.level("On the device, not yet played", status.device_ms, std::max(status.lead_ms, status.device_ms));
  canvas.level("Waiting in the plugin", status.queued_ms, std::max(status.buffer_ms, status.queued_ms));
  canvas.heading("Recent events");
  if (status.events.empty()) {
    canvas.text("none", true);
  }
  constexpr std::size_t kEventsShown = 4;
  const std::size_t first_event =
      status.events.size() > kEventsShown ? status.events.size() - kEventsShown : 0;
  for (std::size_t index = first_event; index < status.events.size(); ++index) {
    canvas.text(status.events.at(index));
  }
  canvas.heading("Delivery delays, seconds observed in each range (last 20 to 30 minutes)");
  canvas.histogram(status.delays);
  canvas.heading("Longest delay in each second, last 10 minutes");
  canvas.timeline(status.timeline);
  // Exact, from the per-second values kept for the timeline.
  std::vector<std::uint16_t> sorted = status.timeline;
  std::ranges::sort(sorted);
  const auto percentile = [&sorted](std::size_t percent) -> unsigned {
    constexpr std::size_t kWhole = 100;
    return sorted.empty() ? 0U : sorted.at(std::min(sorted.size() - 1, (sorted.size() * percent) / kWhole));
  };
  constexpr std::size_t kMedian = 50;
  constexpr std::size_t kP90 = 90;
  constexpr std::size_t kP99 = 99;
  canvas.text(std::format("median {} ms    p90 {} ms    p99 {} ms    longest {} ms (window: {} ms)",
                          percentile(kMedian), percentile(kP90), percentile(kP99),
                          sorted.empty() ? 0U : sorted.back(), status.worst_delay_ms));
  SelectObject(dc, old_font);
}

// Paints through an off-screen bitmap so the once-a-second refresh does not flicker.
void paint(HWND window) {
  PAINTSTRUCT state{};
  HDC screen = BeginPaint(window, &state);
  RECT client{};
  GetClientRect(window, &client);
  HDC memory = CreateCompatibleDC(screen);
  HBITMAP bitmap = CreateCompatibleBitmap(screen, client.right, client.bottom);
  HGDIOBJ old_bitmap = SelectObject(memory, bitmap);
  draw(memory, client);
  BitBlt(screen, 0, 0, client.right, client.bottom, memory, 0, 0, SRCCOPY);
  SelectObject(memory, old_bitmap);
  DeleteObject(bitmap);
  DeleteDC(memory);
  EndPaint(window, &state);
}

LRESULT CALLBACK window_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
    case WM_CREATE:
      SetTimer(window, kRefreshTimer, kRefreshMs, nullptr);
      return 0;
    case WM_DESTROY:
      KillTimer(window, kRefreshTimer);
      return 0;
    case WM_TIMER:
      InvalidateRect(window, nullptr, FALSE);
      return 0;
    case WM_ERASEBKGND:
      return 1;  // paint() covers everything
    case WM_PAINT:
      paint(window);
      return 0;
    default:
      return DefWindowProcW(window, message, wparam, lparam);
  }
}

void register_window_class() {
  static const ATOM registered = [] {
    WNDCLASSEXW description{};
    description.cbSize = sizeof(description);
    description.lpfnWndProc = window_procedure;
    description.hInstance = core_api::get_my_instance();
    description.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    description.lpszClassName = kWindowClass;
    return RegisterClassExW(&description);
  }();
  (void)registered;
}

class StatusPageInstance : public preferences_page_instance {
 public:
  explicit StatusPageInstance(HWND parent) {
    register_window_class();
    RECT area{};
    GetClientRect(parent, &area);
    window_ = CreateWindowExW(WS_EX_CONTROLPARENT, kWindowClass, L"", WS_CHILD | WS_VISIBLE, 0, 0, area.right,
                              area.bottom, parent, nullptr, core_api::get_my_instance(), nullptr);
  }
  ~StatusPageInstance() {
    if (window_ != nullptr && IsWindow(window_) != FALSE) {
      DestroyWindow(window_);
    }
  }
  StatusPageInstance(const StatusPageInstance&) = delete;
  StatusPageInstance& operator=(const StatusPageInstance&) = delete;
  StatusPageInstance(StatusPageInstance&&) = delete;
  StatusPageInstance& operator=(StatusPageInstance&&) = delete;

  // Nothing to apply or reset: the page only shows.
  t_uint32 get_state() override { return preferences_state::dark_mode_supported; }
  fb2k::hwnd_t get_wnd() override { return window_; }
  void apply() override {}
  void reset() override {}

 private:
  HWND window_ = nullptr;
};

class StatusPage : public preferences_page_v3 {
 public:
  const char* get_name() override { return "Chromecast"; }
  GUID get_guid() override { return kPageGuid; }
  GUID get_parent_guid() override { return preferences_page::guid_output; }
  preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent,
                                             preferences_page_callback::ptr /*callback*/) override {
    return fb2k::service_new<StatusPageInstance>(parent);
  }
};

preferences_page_factory_t<StatusPage> g_status_page;

}  // namespace
}  // namespace foc
