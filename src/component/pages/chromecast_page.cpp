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
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "../status.h"
#include "charts.h"
#include "core/attributes.h"
#include "core/delay_histogram.h"
#include "core/rolling_counts.h"
#include "live_page.h"
#include "page_ids.h"

namespace foc {
namespace {

// The stream from what the device plays out to what the plugin holds (core/timing/buffer_stages.h): a
// strip of where it is now, against the device buffer setting, and how far ahead the picture is made;
// then each second's lowest to highest on the device over ten minutes, the stops to buffer ticked
// under them. The sender goes in sends of the send interval and the device acknowledges as they come,
// so the device's share ebbs and flows within a second: its lowest is how near it came to running dry.
void buffers(Canvas& canvas, const StatusSnapshot& status) {
  constexpr double kMillisPerSecond = 1000.0;
  constexpr auto kPictureFresh = std::chrono::seconds(3);
  const auto seconds = [](std::uint32_t ms) { return static_cast<double>(ms) / kMillisPerSecond; };
  canvas.heading("Buffers");
  if (status.lead_ms == 0) {
    canvas.text("Device buffer: unlimited");
  } else if (status.lead_ms < status.lead_target_ms) {
    canvas.text(say("Device buffer: {:.1f} s, growing to {:.1f} s", seconds(status.lead_ms),
                    seconds(status.lead_target_ms)));
  } else if (status.lead_target_ms > status.lead_base_ms) {
    canvas.text(say("Device buffer: {:.1f} s, deepened from {:.1f} s (longest delay {:.1f} s)",
                    seconds(status.lead_ms), seconds(status.lead_base_ms), seconds(status.worst_delay_ms)));
  } else if (status.lead_base_ms < status.lead_configured_ms) {
    canvas.text(say("Device buffer: {:.1f} s ({:.1f} s set; capped at {:.1f} s for the volume slider)",
                    seconds(status.lead_ms), seconds(status.lead_configured_ms),
                    seconds(status.lead_base_ms)));
  } else {
    canvas.text(say("Device buffer: {:.1f} s", seconds(status.lead_ms)));
  }
  const std::array<Canvas::Stage, 3> stages{{{.name = "On the device", .ms = status.on_device_ms},
                                             {.name = "In flight", .ms = status.in_flight_ms},
                                             {.name = "In the plugin", .ms = status.waiting_ms}}};
  const bool picture = status.picture_told != std::chrono::steady_clock::time_point{} &&
                       std::chrono::steady_clock::now() - status.picture_told < kPictureFresh;
  std::optional<std::uint32_t> ahead;
  if (picture) {
    ahead = static_cast<std::uint32_t>(std::max(status.picture_ahead_ms, 0));
  }
  const Line marker = ahead ? say("Picture made to {:.1f} s", seconds(*ahead)) : Line();
  canvas.stages(stages, status.lead_ms, ahead, marker);
  canvas.heading("On the device, each second's lowest to highest, last 10 minutes");
  const std::size_t count = status.device_low_history.size();
  canvas.ranges(
      count, std::max<std::uint64_t>(status.lead_ms, 1),
      [&](std::size_t ago) { return std::uint64_t{status.device_low_history.ago(ago)}; },
      [&](std::size_t ago) { return std::uint64_t{status.device_high_history.ago(ago)}; },
      [&](std::size_t ago) { return status.stop_history.ago(ago) != 0; });
  std::uint32_t lowest = UINT32_MAX;
  std::size_t stops = 0;
  bool in_stop = false;
  for (std::size_t ago = count; ago-- > 0;) {
    lowest = std::min<std::uint32_t>(lowest, status.device_low_history.ago(ago));
    const bool stopped = status.stop_history.ago(ago) != 0;
    stops += stopped && !in_stop ? 1 : 0;
    in_stop = stopped;
  }
  if (count != 0) {
    canvas.text(say("lowest {:.1f} s · stops to buffer {} (marked below)", seconds(lowest), stops), true);
  }
}

int draw(HDC dc, const RECT& client, const StatusSnapshot& status) {
  const Theme theme = current_theme();
  fill(dc, client, theme.background);
  HGDIOBJ old_font = SelectObject(dc, theme.font);
  Canvas canvas(dc, client, theme);
  if (status.device.empty()) {
    canvas.text("Nothing has played through the Chromecast output yet.");
    canvas.text("Start playback to a Chromecast device and this page shows it live.", true);
    SelectObject(dc, old_font);
    return canvas.height(client);
  }
  canvas.text(say("{}: {}", status.device, status.state));
  canvas.text(
      say("{} Hz, {}-bit, as {}    send interval {} ms    foobar2000 buffer {} ms", status.sample_rate,
          status.bits_per_sample, status.flac ? "FLAC" : "WAV", status.send_interval_ms, status.buffer_ms),
      true);
  buffers(canvas, status);
  constexpr std::uint64_t kSecondsPerMinute = 60;
  constexpr std::uint64_t kSecondsPerHour = 3600;
  const waste::Totals& waste = status.waste;
  canvas.text(
      say("Thrown away: {:.0f} s sound, {:.0f} s picture in {} drops ({}:{:02}:{:02} played)",
          waste.sound_seconds, waste.picture_seconds, waste.drops, waste.played_seconds / kSecondsPerHour,
          (waste.played_seconds / kSecondsPerMinute) % kSecondsPerMinute,
          waste.played_seconds % kSecondsPerMinute),
      true);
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
  // The marks are of the last ten minutes (the timeline's seconds); the bars are the
  // histogram's window, twenty to thirty. So the chart says which bars the marks speak
  // for - solid: those ten minutes' seconds, bucket by bucket; faint: older - and marks
  // the window's own worst ("peak") where it lies beyond the ten minutes' largest.
  std::array<Canvas::Marker, 8> all_marks{{{.name = "min", .value_ms = seconds.smallest(), .label = {}},
                                           {.name = "med", .value_ms = seconds.percentile(kP50), .label = {}},
                                           {.name = "p70", .value_ms = seconds.percentile(kP70), .label = {}},
                                           {.name = "p90", .value_ms = seconds.percentile(kP90), .label = {}},
                                           {.name = "p95", .value_ms = seconds.percentile(kP95), .label = {}},
                                           {.name = "p99", .value_ms = seconds.percentile(kP99), .label = {}},
                                           {.name = "max", .value_ms = seconds.largest(), .label = {}},
                                           {.name = "peak", .value_ms = status.worst_delay_ms, .label = {}}}};
  // ("peak" only where the window's worst lies beyond the ten minutes' largest.)
  const std::span<const Canvas::Marker> markers =
      std::span(all_marks).first(status.worst_delay_ms > seconds.largest() ? 8 : 7);
  DelayHistogram::Counts recent{};
  for (std::size_t ago = 0; ago < seconds.size(); ++ago) {
    ++recent.at(RollingCounts<DelayScale>::bucket_of(seconds.ago(ago)));
  }
  canvas.heading("Delivery delays, seconds in each range (solid: last 10 minutes; faint: up to 30)");
  canvas.histogram(status.delays, DelayHistogram::kLowerEdgesMs, Canvas::delay_axis_label,
                   seconds.size() == 0 ? std::span<const Canvas::Marker>{} : markers,
                   Canvas::kDefaultChartLines, recent);
  canvas.heading("Longest delay in each second, last 10 minutes");
  canvas.timeline(status.timeline);
  Line summary;
  for (const Canvas::Marker& marker : markers) {
    summary.append("{}{} {}", summary.empty() ? "" : "   ", marker.name, marker.value_ms);
  }
  summary.add(" ms");
  canvas.text(summary);
  SelectObject(dc, old_font);
  return canvas.height(client);
}

// The page, with the board's figures kept from one painting to the next (their room reused).
class StatusContent final : public PageContent {
 public:
  int draw(HDC dc, const RECT& area) override {
    StatusBoard::instance().snapshot(status_);
    return foc::draw(dc, area, status_);
  }

 private:
  StatusSnapshot status_;
};

class StatusPage : public preferences_page_v3 {
 public:
  const char* get_name() override { return "Chromecast"; }
  GUID get_guid() override { return pages::kChromecastPage; }
  GUID get_parent_guid() override { return preferences_page::guid_output; }
  preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent,
                                             preferences_page_callback::ptr callback) override {
    return fb2k::service_new<LivePageInstance>(parent, std::make_shared<StatusContent>(), std::move(callback),
                                               get_name());
  }
};

preferences_page_factory_t<StatusPage> g_status_page;

}  // namespace
}  // namespace foc
