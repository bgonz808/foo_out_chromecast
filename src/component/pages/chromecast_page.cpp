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
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "charts.h"
#include "core/attributes.h"
#include "../status.h"

namespace foc {
namespace {

constexpr GUID kPageGuid = {0x6f0c3a52, 0x1b7e, 0x4d0a, {0x9c, 0x41, 0x5e, 0x2f, 0x86, 0x0b, 0x7d, 0x13}};
constexpr const wchar_t* kWindowClass = L"foo_out_chromecast.status";
constexpr UINT_PTR kRefreshTimer = 1;
constexpr UINT kRefreshMs = 1000;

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
  canvas.text(std::format("{} Hz, {}-bit, as {}    send interval {} ms    foobar2000 buffer {} ms",
                          status.sample_rate, status.bits_per_sample, status.flac ? "FLAC" : "WAV",
                          status.send_interval_ms, status.buffer_ms),
              true);
  canvas.heading("Buffers");
  canvas.text(status.lead_ms == status.lead_configured_ms
                  ? std::format("Device buffer lead: {} ms", status.lead_ms)
                  : std::format("Device buffer lead: {} ms (configured {} ms, deepened for this link)",
                                status.lead_ms, status.lead_configured_ms));
  canvas.level("On the device, not yet played", status.device_ms, std::max(status.lead_ms, status.device_ms),
               status.device_history);
  canvas.level("Waiting in the plugin", status.queued_ms, std::max(status.buffer_ms, status.queued_ms),
               status.queued_history);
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
  // Exact figures, from the per-second values kept for the timeline (ten minutes).
  const StatusHistory& seconds = status.timeline;
  constexpr std::size_t kP50 = 50;
  constexpr std::size_t kP70 = 70;
  constexpr std::size_t kP90 = 90;
  constexpr std::size_t kP95 = 95;
  constexpr std::size_t kP99 = 99;
  const std::array<Canvas::Marker, 7> markers{{{.name = "min", .value_ms = seconds.smallest()},
                                               {.name = "med", .value_ms = seconds.percentile(kP50)},
                                               {.name = "p70", .value_ms = seconds.percentile(kP70)},
                                               {.name = "p90", .value_ms = seconds.percentile(kP90)},
                                               {.name = "p95", .value_ms = seconds.percentile(kP95)},
                                               {.name = "p99", .value_ms = seconds.percentile(kP99)},
                                               {.name = "max", .value_ms = seconds.largest()}}};
  canvas.heading("Delivery delays, seconds observed in each range (last 20 to 30 minutes)");
  canvas.histogram(
      status.delays, DelayHistogram::kLowerEdgesMs, Canvas::delay_axis_label,
      seconds.size() == 0 ? std::span<const Canvas::Marker>{} : std::span<const Canvas::Marker>(markers));
  canvas.heading("Longest delay in each second, last 10 minutes");
  canvas.timeline(status.timeline);
  std::string summary;
  for (const Canvas::Marker& marker : markers) {
    summary += std::format("{}{} {}", summary.empty() ? "" : "   ", marker.name, marker.value_ms);
  }
  canvas.text(summary + " ms");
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
