// Preferences > Playback > Output > Chromecast: a live view of the output - what the
// device is doing, how full the buffers are, and how delivery to the device has
// been going. Read-only for now; the settings themselves are still under Advanced.
//
// The page is one window that paints everything itself, in foobar2000's colours and
// font, so it follows dark mode without themed controls. It repaints once a second,
// scrolls when it does not fit, and only exists while the page is open (live_page.h).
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

#include "../status.h"
#include "charts.h"
#include "core/attributes.h"
#include "live_page.h"

namespace foc {
namespace {

constexpr GUID kPageGuid = {0x6f0c3a52, 0x1b7e, 0x4d0a, {0x9c, 0x41, 0x5e, 0x2f, 0x86, 0x0b, 0x7d, 0x13}};

int draw(HDC dc, const RECT& client) {
  const Theme theme = current_theme();
  fill(dc, client, theme.background);
  HGDIOBJ old_font = SelectObject(dc, theme.font);
  const StatusSnapshot status = StatusBoard::instance().snapshot();
  Canvas canvas(dc, client, theme);
  if (status.device.empty()) {
    canvas.text("Nothing has played through the Chromecast output yet.");
    canvas.text("Start playback to a Chromecast device and this page shows it live.", true);
    SelectObject(dc, old_font);
    return canvas.height(client);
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
  return canvas.height(client);
}

class StatusPage : public preferences_page_v3 {
 public:
  const char* get_name() override { return "Chromecast"; }
  GUID get_guid() override { return kPageGuid; }
  GUID get_parent_guid() override { return preferences_page::guid_output; }
  preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent,
                                             preferences_page_callback::ptr /*callback*/) override {
    return fb2k::service_new<LivePageInstance>(parent, draw);
  }
};

preferences_page_factory_t<StatusPage> g_status_page;

}  // namespace
}  // namespace foc
