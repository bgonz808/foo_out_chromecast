#include "seek_watch.h"

#include <SDK/foobar2000.h>

#include <chrono>
#include <optional>

#include "core/attributes.h"
#include "core/sync.h"

namespace foc {
namespace {

using Clock = std::chrono::steady_clock;

struct LastSeek {
  Mutex mutex;
  metadb_handle_ptr track FOC_GUARDED_BY(mutex);
  double position FOC_GUARDED_BY(mutex) = 0.0;
  Clock::time_point when FOC_GUARDED_BY(mutex);
  metadb_handle_ptr new_track FOC_GUARDED_BY(mutex);  // the track playback last moved to
};

LastSeek& last_seek() {
  static LastSeek seek;
  return seek;
}

// On foobar2000's main thread, as playback callbacks are.
class SeekWatch : public play_callback_static {
 public:
  unsigned get_flags() override {
    return static_cast<unsigned>(flag_on_playback_seek) | static_cast<unsigned>(flag_on_playback_new_track);
  }
  void on_playback_seek(double position) override {
    metadb_handle_ptr track;
    if (!playback_control::get()->get_now_playing(track)) {
      track.release();
    }
    LastSeek& seek = last_seek();
    const MutexLock lock(seek.mutex);
    seek.track = track;
    seek.position = position;
    seek.when = Clock::now();
  }

  void on_playback_starting(play_control::t_track_command /*command*/, bool /*paused*/) override {}
  void on_playback_new_track(metadb_handle_ptr track) override {
    LastSeek& seek = last_seek();
    const MutexLock lock(seek.mutex);
    seek.new_track = track;
  }
  void on_playback_stop(play_control::t_stop_reason /*reason*/) override {}
  void on_playback_pause(bool /*state*/) override {}
  void on_playback_edited(metadb_handle_ptr /*track*/) override {}
  void on_playback_dynamic_info(const file_info& /*info*/) override {}
  void on_playback_dynamic_info_track(const file_info& /*info*/) override {}
  void on_playback_time(double /*position*/) override {}
  void on_volume_change(float /*volume*/) override {}
};

play_callback_static_factory_t<SeekWatch> g_seek_watch;

}  // namespace

std::optional<double> recent_seek(const metadb_handle_ptr& track, std::chrono::milliseconds within) {
  LastSeek& seek = last_seek();
  const MutexLock lock(seek.mutex);
  if (track.is_empty() || seek.track != track || Clock::now() - seek.when > within) {
    return std::nullopt;
  }
  return seek.position;
}

metadb_handle_ptr last_new_track() {
  LastSeek& seek = last_seek();
  const MutexLock lock(seek.mutex);
  return seek.new_track;
}

}  // namespace foc
