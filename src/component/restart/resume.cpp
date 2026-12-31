// Picking up after foobar2000 is restarted.
//
// When foobar2000 exits while playing to a Cast device, the device still holds
// audio and carries on playing it (the output leaves the receiver running; see
// OutputChromecast's destructor). foobar2000 itself remembers only the position it
// had reached when it quit, so on restart it would replay whatever the device
// played in the meantime. This file closes that gap: at shutdown it notes where
// playback was, how much audio the device held and when; at the first track
// started afterwards - if it is the same track, soon enough - it moves playback
// forward by what the device has played since.
//
// It starts playback itself only while the device still plays what it was left with
// (start_if_handing_over); later, foobar2000's own "resume playback after restart"
// starts it, and this only corrects the position. If the device's buffer ran into the
// next track, nothing is corrected and foobar2000's own position stands. How long the
// restart took is told on the Console (restart_report.h).
#include <SDK/foobar2000.h>

#include <SDK/configStore.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "../settings.h"
#include "../status.h"
#include "core/log.h"
#include "restart_report.h"
#include "resume.h"

namespace foc {
namespace {

constexpr const char* kResumeKey = "foo_out_chromecast.resume";
// v2 adds what was sent and not played; a v1 note (from an earlier build) is still read.
constexpr std::string_view kFormatTag = "v2";
constexpr std::string_view kFirstFormatTag = "v1";
// A note older than this is ignored: the device will have long stopped.
constexpr std::int64_t kMaxAgeMs = std::int64_t{10} * 60 * 1000;
// Do not seek into the last moments of a track.
constexpr double kEndGuardSeconds = 2.0;
constexpr double kMillisecondsPerSecond = 1000.0;

std::int64_t wall_clock_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

struct ResumeNote {
  std::int64_t saved_at_ms = 0;
  double position_seconds = 0.0;  // what was being heard at shutdown
  std::uint32_t device_ms = 0;    // audio read and not played: sent, and waiting to be sent
  std::uint32_t subsong = 0;
  // Sent to the device and not played: what it can still play once foobar2000 has closed
  // (what waits in the plugin is dropped). None in a v1 note.
  std::optional<std::uint32_t> sent_ms;
  std::string path;
};

std::string encode(const ResumeNote& note) {
  return std::format("{}|{}|{:.3f}|{}|{}|{}|{}", kFormatTag, note.saved_at_ms, note.position_seconds,
                     note.device_ms, note.subsong, note.sent_ms.value_or(0), note.path);
}

template <typename Number>
bool parse_number(std::string_view text, Number& out) {
  return std::from_chars(std::to_address(text.begin()), std::to_address(text.end()), out).ec == std::errc{};
}

std::optional<ResumeNote> decode(std::string_view text) {
  constexpr std::size_t kMostFields = 6;  // before the path, which may itself contain '|'
  std::array<std::string_view, kMostFields> fields{};
  const std::string_view tag = text.substr(0, text.find('|'));
  const bool first_format = tag == kFirstFormatTag;
  if (tag != kFormatTag && !first_format) {
    return std::nullopt;
  }
  const std::size_t count = first_format ? kMostFields - 1 : kMostFields;
  for (std::size_t field = 0; field < count; ++field) {
    const std::size_t bar = text.find('|');
    if (bar == std::string_view::npos) {
      return std::nullopt;
    }
    fields.at(field) = text.substr(0, bar);
    text.remove_prefix(bar + 1);
  }
  ResumeNote note;
  if (!parse_number(fields.at(1), note.saved_at_ms) || !parse_number(fields.at(2), note.position_seconds) ||
      !parse_number(fields.at(3), note.device_ms) || !parse_number(fields.at(4), note.subsong) ||
      text.empty()) {
    return std::nullopt;
  }
  if (!first_format) {
    std::uint32_t sent = 0;
    if (!parse_number(fields.at(5), sent)) {
      return std::nullopt;
    }
    note.sent_ms = sent;
  }
  note.path = std::string(text);
  return note;
}

// What the output said the device held as it went away (resume::held_at_close), and when
// (wall clock; 0: not said). It and the note come in either order as foobar2000 closes.
std::atomic<std::uint32_t> g_held_ms{0};
std::atomic<std::int64_t> g_held_at_ms{0};

// `note` with the output's own last word on what the device holds, as of the note's moment:
// all of it sent, none waiting.
bool apply_held(ResumeNote& note) {
  constexpr std::int64_t kSameClosingMs = 5000;
  const std::int64_t held_at = g_held_at_ms.load();
  if (held_at == 0 || std::abs(held_at - note.saved_at_ms) > kSameClosingMs) {
    return false;  // (a note from an earlier closing is not this one's)
  }
  const std::int64_t held = std::int64_t{g_held_ms.load()} + (held_at - note.saved_at_ms);
  note.device_ms = static_cast<std::uint32_t>(std::max<std::int64_t>(held, 0));
  note.sent_ms = note.device_ms;
  return true;
}

// This run takes over from the one before (resume::handing_over), and its seek is still due
// (resume::seek_due); armed as foobar2000 starts, each for a limited time.
std::atomic<bool> g_handing_over{false};
std::atomic<bool> g_seek_due{false};
std::atomic<std::int64_t> g_armed_at_ms{0};

bool armed_lately() {
  constexpr std::int64_t kArmedForMs = 15000;
  return wall_clock_ms() - g_armed_at_ms.load() < kArmedForMs;
}

void disarm() {
  g_handing_over.store(false);
  g_seek_due.store(false);
}

// A note fresh enough to tell the restart it was left for (restart_report.h).
void watch_restart(const ResumeNote& note) {
  const std::int64_t age_ms = wall_clock_ms() - note.saved_at_ms;
  if (age_ms >= 0 && age_ms <= kMaxAgeMs) {
    restart_report::begin(note.saved_at_ms, note.sent_ms);
  }
}

class ResumeTracker : public play_callback_static {
 public:
  unsigned get_flags() override {
    return static_cast<unsigned>(flag_on_playback_new_track) | static_cast<unsigned>(flag_on_playback_stop) |
           static_cast<unsigned>(flag_on_playback_seek) | static_cast<unsigned>(flag_on_playback_time);
  }

  void on_playback_new_track(metadb_handle_ptr track) override {
    path_ = track->get_path();
    subsong_ = track->get_subsong_index();
    tick(0.0);
    if (!std::exchange(checked_, true)) {
      resume(track);
      restart_report::playback_began();
    }
  }
  void on_playback_time(double position) override { tick(position); }
  void on_playback_seek(double position) override { tick(position); }

  void on_playback_stop(play_control::t_stop_reason reason) override {
    if (reason != play_control::stop_reason_shutting_down || !via_chromecast_ || path_.empty() ||
        !settings::resume_on_restart()) {
      return;
    }
    const StatusSnapshot status = StatusBoard::instance().snapshot();
    const double since_tick =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - ticked_).count();
    ResumeNote note{.saved_at_ms = wall_clock_ms(),
                    .position_seconds = position_ + since_tick,
                    .device_ms = status.device_ms,
                    .subsong = subsong_,
                    .sent_ms = status.on_device_ms + status.in_flight_ms,
                    .path = path_};
    (void)apply_held(note);
    fb2k::configStore::get()->setConfigString(kResumeKey, encode(note).c_str());
    const std::uint32_t sent = note.sent_ms.value_or(0);
    log(LogLevel::Info,
        "shutting down at {:.1f} s into the track: the device holds {:.2f} s, {:.2f} s more was not yet "
        "sent; "
        "noted for the next start",
        note.position_seconds, static_cast<double>(sent) / kMillisecondsPerSecond,
        static_cast<double>(note.device_ms - std::min(note.device_ms, sent)) / kMillisecondsPerSecond);
  }

  void on_playback_starting(play_control::t_track_command /*command*/, bool /*paused*/) override {}
  void on_playback_pause(bool /*state*/) override {}
  void on_playback_edited(metadb_handle_ptr /*track*/) override {}
  void on_playback_dynamic_info(const file_info& /*info*/) override {}
  void on_playback_dynamic_info_track(const file_info& /*info*/) override {}
  void on_volume_change(float /*volume*/) override {}

 private:
  void tick(double position) {
    position_ = position;
    ticked_ = std::chrono::steady_clock::now();
    // Whether this playback is going through the Chromecast output right now.
    via_chromecast_ = StatusBoard::instance().active();
  }

  // Once per run, for the first track played: act on the note left at shutdown.
  static void resume(const metadb_handle_ptr& track) {
    const auto store = fb2k::configStore::get();
    const fb2k::stringRef stored = store->getConfigString(kResumeKey);
    store->setConfigString(kResumeKey, "");  // single use, whatever happens next
    const std::optional<ResumeNote> note = decode(stored->c_str());
    if (!note) {
      disarm();
      return;
    }
    watch_restart(*note);
    const std::int64_t age_ms = wall_clock_ms() - note->saved_at_ms;
    if (age_ms < 0 || age_ms > kMaxAgeMs || note->path != track->get_path() ||
        note->subsong != track->get_subsong_index()) {
      disarm();
      return;
    }
    // The device went on playing until it ran out of what it held. Handing over, the new
    // stream is queued behind the old one: it continues where that one ends.
    const std::int64_t played_ms = g_handing_over.load() && armed_lately()
                                       ? std::int64_t{note->device_ms}
                                       : std::min<std::int64_t>(age_ms, note->device_ms);
    const double advanced = static_cast<double>(played_ms) / kMillisecondsPerSecond;
    const double target = note->position_seconds + advanced;
    if (target + kEndGuardSeconds >= track->get_length()) {
      log(LogLevel::Info,
          "the device played past the end of the track while foobar2000 was closed; not adjusting");
      disarm();
      return;
    }
    log(LogLevel::Info,
        "resuming {:.1f} s further on, where the device got to while foobar2000 was closed ({:.1f} s)",
        advanced, target);
    // Not from inside the callback: let foobar2000 finish starting the track first.
    fb2k::inMainThread([target] { playback_control::get()->playback_seek(target); });
  }

  std::string path_;
  std::uint32_t subsong_ = 0;
  double position_ = 0.0;
  std::chrono::steady_clock::time_point ticked_ = std::chrono::steady_clock::now();
  bool via_chromecast_ = false;
  bool checked_ = false;
};

play_callback_static_factory_t<ResumeTracker> g_resume_tracker;

// Starts playback again after a restart, but only while the device is still
// playing what it was left with (plus a few seconds). Later than that, music
// starting by itself would be a surprise; the note still corrects the position
// if the user presses play.
void start_if_handing_over() {
  constexpr std::int64_t kGraceMs = 5000;
  if (!settings::resume_on_restart()) {
    return;
  }
  const fb2k::stringRef stored = fb2k::configStore::get()->getConfigString(kResumeKey);
  const std::optional<ResumeNote> note = decode(stored->c_str());
  if (!note) {
    return;
  }
  watch_restart(*note);
  const std::int64_t age_ms = wall_clock_ms() - note->saved_at_ms;
  if (age_ms < 0 || age_ms > static_cast<std::int64_t>(note->device_ms) + kGraceMs) {
    return;
  }
  const auto playback = playback_control::get();
  if (playback->is_playing()) {
    return;  // foobar2000's own resume got there first
  }
  log(LogLevel::Info, "the device is still playing from before the restart; resuming playback");
  restart_report::starting_playback();
  playback->start();
}

// As foobar2000 starts, before anything plays: is the device still playing what it was left
// with? Then the first stream continues it (resume.h).
void arm_if_handing_over() {
  constexpr std::int64_t kGraceMs = 5000;
  if (!settings::resume_on_restart()) {
    return;
  }
  const std::optional<ResumeNote> note =
      decode(fb2k::configStore::get()->getConfigString(kResumeKey)->c_str());
  if (!note) {
    return;
  }
  const std::int64_t age_ms = wall_clock_ms() - note->saved_at_ms;
  if (age_ms < 0 || age_ms > static_cast<std::int64_t>(note->device_ms) + kGraceMs) {
    return;
  }
  g_armed_at_ms.store(wall_clock_ms());
  g_handing_over.store(true);
  g_seek_due.store(true);
}

class ResumeStartup : public initquit {
 public:
  // After start-up has finished, not during it.
  void on_init() override {
    arm_if_handing_over();
    fb2k::inMainThread([] { start_if_handing_over(); });
  }
  void on_quit() override {}
};

initquit_factory_t<ResumeStartup> g_resume_startup;

}  // namespace

namespace resume {

bool handing_over() noexcept {
  return g_handing_over.load() && armed_lately();
}

bool take_first_stream() noexcept {
  return g_handing_over.exchange(false) && armed_lately();
}

bool seek_due() noexcept {
  return g_seek_due.load() && armed_lately();
}

void seek_landed() noexcept {
  g_seek_due.store(false);
}

void held_at_close(std::uint32_t held_ms) {
  g_held_ms.store(held_ms);
  g_held_at_ms.store(wall_clock_ms());
  const fb2k::configStore::ptr store = fb2k::configStore::get();
  std::optional<ResumeNote> note = decode(store->getConfigString(kResumeKey)->c_str());
  if (!note || !apply_held(*note)) {
    return;  // the note comes after: on_playback_stop applies it
  }
  store->setConfigString(kResumeKey, encode(*note).c_str());
}

}  // namespace resume
}  // namespace foc
