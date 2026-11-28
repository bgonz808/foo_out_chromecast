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
// It needs foobar2000's own "resume playback after restart" behaviour to start
// playback; it only corrects the position. If the device's buffer ran into the next
// track, nothing is corrected and foobar2000's own position stands.
#include <SDK/foobar2000.h>

#include <SDK/configStore.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "core/log.h"
#include "settings.h"
#include "status.h"

namespace foc {
namespace {

constexpr const char* kResumeKey = "foo_out_chromecast.resume";
constexpr std::string_view kFormatTag = "v1";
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
  std::uint32_t device_ms = 0;    // audio the device still held
  std::uint32_t subsong = 0;
  std::string path;
};

std::string encode(const ResumeNote& note) {
  return std::format("{}|{}|{:.3f}|{}|{}|{}", kFormatTag, note.saved_at_ms, note.position_seconds,
                     note.device_ms, note.subsong, note.path);
}

template <typename Number>
bool parse_number(std::string_view text, Number& out) {
  return std::from_chars(std::to_address(text.begin()), std::to_address(text.end()), out).ec == std::errc{};
}

std::optional<ResumeNote> decode(std::string_view text) {
  constexpr std::size_t kFields = 5;  // before the path, which may itself contain '|'
  std::array<std::string_view, kFields> fields{};
  for (std::string_view& field : fields) {
    const std::size_t bar = text.find('|');
    if (bar == std::string_view::npos) {
      return std::nullopt;
    }
    field = text.substr(0, bar);
    text.remove_prefix(bar + 1);
  }
  ResumeNote note;
  if (fields.at(0) != kFormatTag || !parse_number(fields.at(1), note.saved_at_ms) ||
      !parse_number(fields.at(2), note.position_seconds) || !parse_number(fields.at(3), note.device_ms) ||
      !parse_number(fields.at(4), note.subsong) || text.empty()) {
    return std::nullopt;
  }
  note.path = std::string(text);
  return note;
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
    const ResumeNote note{.saved_at_ms = wall_clock_ms(),
                          .position_seconds = position_ + since_tick,
                          .device_ms = status.device_ms,
                          .subsong = subsong_,
                          .path = path_};
    fb2k::configStore::get()->setConfigString(kResumeKey, encode(note).c_str());
    log(LogLevel::Info,
        "shutting down at {:.1f} s with {} ms of audio on the device; noted for the next start",
        note.position_seconds, note.device_ms);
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
    via_chromecast_ = StatusBoard::instance().snapshot().active;
  }

  // Once per run, for the first track played: act on the note left at shutdown.
  static void resume(const metadb_handle_ptr& track) {
    const auto store = fb2k::configStore::get();
    const fb2k::stringRef stored = store->getConfigString(kResumeKey);
    store->setConfigString(kResumeKey, "");  // single use, whatever happens next
    const std::optional<ResumeNote> note = decode(stored->c_str());
    if (!note) {
      return;
    }
    const std::int64_t age_ms = wall_clock_ms() - note->saved_at_ms;
    if (age_ms < 0 || age_ms > kMaxAgeMs || note->path != track->get_path() ||
        note->subsong != track->get_subsong_index()) {
      return;
    }
    // The device went on playing until it ran out of what it held.
    const double advanced =
        static_cast<double>(std::min<std::int64_t>(age_ms, note->device_ms)) / kMillisecondsPerSecond;
    const double target = note->position_seconds + advanced;
    if (target + kEndGuardSeconds >= track->get_length()) {
      log(LogLevel::Info,
          "the device played past the end of the track while foobar2000 was closed; not adjusting");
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
  const std::int64_t age_ms = wall_clock_ms() - note->saved_at_ms;
  if (age_ms < 0 || age_ms > static_cast<std::int64_t>(note->device_ms) + kGraceMs) {
    return;
  }
  const auto playback = playback_control::get();
  if (playback->is_playing()) {
    return;  // foobar2000's own resume got there first
  }
  log(LogLevel::Info, "the device is still playing from before the restart; resuming playback");
  playback->start();
}

class ResumeStartup : public initquit {
 public:
  // After start-up has finished, not during it.
  void on_init() override {
    fb2k::inMainThread([] { start_if_handing_over(); });
  }
  void on_quit() override {}
};

initquit_factory_t<ResumeStartup> g_resume_startup;

}  // namespace
}  // namespace foc
