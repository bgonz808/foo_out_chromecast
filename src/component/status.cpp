#include "status.h"

#include <SDK/foobar2000.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <limits>
#include <string>
#include <utility>

#include "core/trace.h"

namespace foc {
namespace {

std::string clock_time() {
  SYSTEMTIME now{};
  GetLocalTime(&now);
  return std::format("{:02}:{:02}:{:02}", now.wHour, now.wMinute, now.wSecond);
}

}  // namespace

StatusBoard& StatusBoard::instance() {
  static StatusBoard board;
  return board;
}

namespace {

std::uint16_t saturate(std::uint32_t value) {
  return static_cast<std::uint16_t>(
      std::min<std::uint32_t>(value, std::numeric_limits<std::uint16_t>::max()));
}

}  // namespace

void StatusBoard::publish(const StatusSnapshot& report) {
  const MutexLock lock(mutex_);
  // The report carries the latest figures; the histories and events are the board's.
  StatusHistory timeline = current_.timeline;
  StatusHistory device_low_history = current_.device_low_history;
  StatusHistory device_high_history = current_.device_high_history;
  StatusHistory flight_history = current_.flight_history;
  StatusHistory waiting_history = current_.waiting_history;
  const RollingSeries<std::uint8_t, kStatusSeconds> stop_history = current_.stop_history;
  std::vector<std::string> events = std::move(current_.events);
  const waste::Totals waste = current_.waste;
  const std::int32_t picture_ahead_ms = current_.picture_ahead_ms;
  const std::chrono::steady_clock::time_point picture_told = current_.picture_told;
  current_ = report;
  current_.waste = waste;
  current_.picture_ahead_ms = picture_ahead_ms;
  current_.picture_told = picture_told;
  current_.active = true;
  if (report.delay_observed) {
    timeline.push(saturate(report.last_delay_ms));
  }
  device_low_history.push(saturate(report.on_device_low_ms));
  device_high_history.push(saturate(report.on_device_high_ms));
  flight_history.push(saturate(report.in_flight_ms));
  waiting_history.push(saturate(report.waiting_ms));
  current_.timeline = timeline;
  current_.device_low_history = device_low_history;
  current_.device_high_history = device_high_history;
  current_.flight_history = flight_history;
  current_.waiting_history = waiting_history;
  current_.stop_history = stop_history;
  current_.stop_history.push(report.stopped ? 1 : 0);
  current_.events = std::move(events);
}

void StatusBoard::add_event(std::string text) {
  const MutexLock lock(mutex_);
  current_.events.push_back(clock_time() + "  " + std::move(text));
  if (current_.events.size() > kMaxEvents) {
    current_.events.erase(current_.events.begin());
  }
}

void StatusBoard::set_inactive() {
  const MutexLock lock(mutex_);
  current_.active = false;
  current_.state = "stopped";
}

void StatusBoard::add_drop(double sound_seconds, double picture_seconds) {
  const MutexLock lock(mutex_);
  ++current_.waste.drops;
  current_.waste.sound_seconds += sound_seconds;
  current_.waste.picture_seconds += picture_seconds;
}

void StatusBoard::add_played_second() {
  const MutexLock lock(mutex_);
  ++current_.waste.played_seconds;
}

StreamLog& stream_log() {
  constexpr std::uintmax_t kMostBytes = std::uintmax_t{4} << 20U;  // ~200 hours of playing
  static StreamLog log = [] {
    std::wstring folder(MAX_PATH + 1, L'\0');
    folder.resize(GetTempPathW(static_cast<DWORD>(folder.size()), folder.data()));
    return StreamLog(std::filesystem::path(folder) / L"foo_out_chromecast-streams.csv", kMostBytes);
  }();
  return log;
}

StatusSnapshot StatusBoard::snapshot() const {
  const MutexLock lock(mutex_);
  return current_;
}

void StatusBoard::snapshot(StatusSnapshot& into) const {
  const MutexLock lock(mutex_);
  into = current_;
}

bool StatusBoard::active() const {
  const MutexLock lock(mutex_);
  return current_.active;
}

namespace {

std::atomic<std::uint32_t> g_source_bits{
    0};  // the track foobar2000 decodes: its bits a sample (0: none told)

// On foobar2000's main thread, as playback callbacks are: the new track's bits a sample (a lossy
// format tells none).
class SourceWatch : public play_callback_static {
 public:
  unsigned get_flags() override { return static_cast<unsigned>(flag_on_playback_new_track); }
  void on_playback_starting(play_control::t_track_command /*command*/, bool /*paused*/) override {}
  void on_playback_new_track(metadb_handle_ptr track) override {
    constexpr t_int64 kMostBits = 64;
    const t_int64 bits = track->get_info_ref()->info().info_get_int("bitspersample");
    g_source_bits.store(bits > 0 && bits <= kMostBits ? static_cast<std::uint32_t>(bits) : 0);
  }
  void on_playback_stop(play_control::t_stop_reason /*reason*/) override {}
  void on_playback_seek(double /*position*/) override {}
  void on_playback_pause(bool /*state*/) override {}
  void on_playback_edited(metadb_handle_ptr /*track*/) override {}
  void on_playback_dynamic_info(const file_info& /*info*/) override {}
  void on_playback_dynamic_info_track(const file_info& /*info*/) override {}
  void on_playback_time(double /*position*/) override {}
  void on_volume_change(float /*volume*/) override {}
};
// The SDK's registration macros expand to code this project's lint rules would reject.
// NOLINTBEGIN
play_callback_static_factory_t<SourceWatch> g_source_watch;
// NOLINTEND

}  // namespace

void StatusBoard::sound(SoundNow& into) const {
  const MutexLock lock(mutex_);
  into = current_.sound;
  into.known = into.known && current_.active;
  into.source_bits = static_cast<std::uint8_t>(g_source_bits.load());
}

DeliveryNow StatusBoard::delivery() const {
  const MutexLock lock(mutex_);
  if (!current_.active) {
    return {};
  }
  return DeliveryNow{.sample_rate = current_.sample_rate,
                     .buffer_ms = current_.lead_ms,
                     .on_device_ms = current_.on_device_ms,
                     .waiting_ms = current_.waiting_ms,
                     .last_delay_ms = current_.last_delay_ms,
                     .round_trip_us = current_.round_trip_us,
                     .round_trip_spread_us = current_.round_trip_spread_us,
                     .delay_observed = current_.delay_observed};
}

void StatusBoard::note_picture_ahead(std::int32_t ahead_ms) {
  const MutexLock lock(mutex_);
  current_.picture_ahead_ms = ahead_ms;
  current_.picture_told = ahead_ms == trace::kNotPlaying ? std::chrono::steady_clock::time_point{}
                                                         : std::chrono::steady_clock::now();
}

}  // namespace foc
