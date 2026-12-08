#include "release_watch.h"

#include <SDK/foobar2000.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "core/attributes.h"
#include "core/sync.h"

namespace foc::layout {
namespace {

// foobar2000's playback orders, by their place in its list (playback_order_get_name): only
// these two say what comes next.
constexpr t_size kOrderDefault = 0;
constexpr t_size kOrderRepeatPlaylist = 1;

struct Watched {
  Mutex mutex;
  // The tracks played before, a ring: the oldest at `oldest`.
  std::array<metadb_handle_ptr, kMostPlayed> played FOC_GUARDED_BY(mutex);
  std::size_t played_count FOC_GUARDED_BY(mutex) = 0;
  std::size_t oldest FOC_GUARDED_BY(mutex) = 0;
  metadb_handle_ptr current FOC_GUARDED_BY(mutex);
  std::array<metadb_handle_ptr, kMostComing> coming FOC_GUARDED_BY(mutex);
  std::size_t coming_count FOC_GUARDED_BY(mutex) = 0;
  std::atomic<std::uint64_t> version{0};  // (raised under the mutex)
};

Watched& watched() {
  static Watched kept;
  return kept;
}

// Main thread only: what comes after `track` - the queue, then the playing playlist in order -
// into `out`. How many.
std::size_t find_coming(const metadb_handle_ptr& track, std::array<metadb_handle_ptr, kMostComing>& out) {
  std::size_t count = 0;
  const auto add = [&out, &count](const metadb_handle_ptr& item) {
    if (count < out.size() && item.is_valid()) {
      out.at(count++) = item;
    }
  };
  const playlist_manager::ptr playlists = playlist_manager::get();
  pfc::list_t<t_playback_queue_item> queue;
  playlists->queue_get_contents(queue);
  for (t_size at = 0; at < queue.get_count(); ++at) {
    add(queue[at].m_handle);
  }
  const t_size order = playlists->playback_order_get_active();
  t_size playlist = 0;
  t_size item = 0;
  if ((order != kOrderDefault && order != kOrderRepeatPlaylist) || track.is_empty()) {
    return count;
  }
  // Where foobar2000 says the playing item is. As a track starts it may not say yet (seen in
  // the sandbox: the playing playlist known, the item not): the track is looked for there.
  if (!playlists->get_playing_item_location(&playlist, &item)) {
    playlist = playlists->get_playing_playlist();
    item = SIZE_MAX;  // (none: looked for)
  }
  if (playlist >= playlists->get_playlist_count()) {
    return count;
  }
  const t_size items = playlists->playlist_get_item_count(playlist);
  if ((item >= items || playlists->playlist_get_item_handle(playlist, item) != track) &&
      !playlists->playlist_find_item(playlist, track, item)) {
    return count;
  }
  for (t_size step = 1; step < items && count < out.size(); ++step) {
    const t_size at = item + step;
    if (at >= items && order != kOrderRepeatPlaylist) {
      break;
    }
    add(playlists->playlist_get_item_handle(playlist, at % items));
  }
  return count;
}

// Main thread only: `track` starts (none: the coming tracks of the current one again).
void note(const metadb_handle_ptr* track) {
  Watched& kept = watched();
  metadb_handle_ptr current;
  if (track == nullptr) {
    const MutexLock lock(kept.mutex);
    current = kept.current;
  } else {
    current = *track;
  }
  std::array<metadb_handle_ptr, kMostComing> coming;
  const std::size_t count = find_coming(current, coming);
  const MutexLock lock(kept.mutex);
  if (track != nullptr && kept.current.is_valid() && kept.current != *track) {
    if (kept.played_count < kMostPlayed) {
      kept.played.at((kept.oldest + kept.played_count) % kMostPlayed) = kept.current;
      ++kept.played_count;
    } else {
      kept.played.at(kept.oldest) = kept.current;  // the oldest goes
      kept.oldest = (kept.oldest + 1) % kMostPlayed;
    }
  }
  kept.current = std::move(current);
  for (std::size_t at = 0; at < kMostComing; ++at) {
    if (at < count) {
      kept.coming.at(at) = std::move(coming.at(at));
    } else {
      kept.coming.at(at).release();
    }
  }
  kept.coming_count = count;
  kept.version.fetch_add(1);
}

// On foobar2000's main thread, as playback callbacks are.
class PlaybackWatch : public play_callback_static {
 public:
  unsigned get_flags() override { return static_cast<unsigned>(flag_on_playback_new_track); }
  void on_playback_starting(play_control::t_track_command /*command*/, bool /*paused*/) override {}
  void on_playback_new_track(metadb_handle_ptr track) override { note(&track); }
  void on_playback_stop(play_control::t_stop_reason /*reason*/) override {}
  void on_playback_seek(double /*position*/) override {}
  void on_playback_pause(bool /*state*/) override {}
  void on_playback_edited(metadb_handle_ptr /*track*/) override {}
  void on_playback_dynamic_info(const file_info& /*info*/) override {}
  void on_playback_dynamic_info_track(const file_info& /*info*/) override {}
  void on_playback_time(double /*position*/) override {}
  void on_volume_change(float /*volume*/) override {}
};

// The playing playlist edited, or the order changed: what comes next again (main thread).
class PlaylistWatch : public playlist_callback_static {
 public:
  unsigned get_flags() override {
    return static_cast<unsigned>(flag_on_items_added) | static_cast<unsigned>(flag_on_items_reordered) |
           static_cast<unsigned>(flag_on_items_removed) | static_cast<unsigned>(flag_on_items_replaced) |
           static_cast<unsigned>(flag_on_playback_order_changed);
  }
  void on_items_added(t_size playlist, t_size /*start*/,
                      const pfc::list_base_const_t<metadb_handle_ptr>& /*data*/,
                      const bit_array& /*selection*/) override {
    again_if_playing(playlist);
  }
  void on_items_reordered(t_size playlist, const t_size* /*order*/, t_size /*count*/) override {
    again_if_playing(playlist);
  }
  void on_items_removing(t_size /*playlist*/, const bit_array& /*mask*/, t_size /*old_count*/,
                         t_size /*new_count*/) override {}
  void on_items_removed(t_size playlist, const bit_array& /*mask*/, t_size /*old_count*/,
                        t_size /*new_count*/) override {
    again_if_playing(playlist);
  }
  void on_items_selection_change(t_size /*playlist*/, const bit_array& /*affected*/,
                                 const bit_array& /*state*/) override {}
  void on_item_focus_change(t_size /*playlist*/, t_size /*from*/, t_size /*to*/) override {}
  void on_items_modified(t_size /*playlist*/, const bit_array& /*mask*/) override {}
  void on_items_modified_fromplayback(t_size /*playlist*/, const bit_array& /*mask*/,
                                      play_control::t_display_level /*level*/) override {}
  void on_items_replaced(t_size playlist, const bit_array& /*mask*/,
                         const pfc::list_base_const_t<t_on_items_replaced_entry>& /*data*/) override {
    again_if_playing(playlist);
  }
  void on_item_ensure_visible(t_size /*playlist*/, t_size /*index*/) override {}
  void on_playlist_activate(t_size /*old*/, t_size /*now*/) override {}
  void on_playlist_created(t_size /*index*/, const char* /*name*/, t_size /*length*/) override {}
  void on_playlists_reorder(const t_size* /*order*/, t_size /*count*/) override {}
  void on_playlists_removing(const bit_array& /*mask*/, t_size /*old_count*/, t_size /*new_count*/) override {
  }
  void on_playlists_removed(const bit_array& /*mask*/, t_size /*old_count*/, t_size /*new_count*/) override {}
  void on_playlist_renamed(t_size /*index*/, const char* /*name*/, t_size /*length*/) override {}
  void on_default_format_changed() override {}
  void on_playback_order_changed(t_size /*index*/) override { note(nullptr); }
  void on_playlist_locked(t_size /*playlist*/, bool /*locked*/) override {}

 private:
  static void again_if_playing(t_size playlist) {
    if (playlist == playlist_manager::get()->get_playing_playlist()) {
      note(nullptr);
    }
  }
};

// At quit the tracks kept are let go, before foobar2000's library is.
class LetGoAtQuit : public initquit {
 public:
  void on_init() override {}
  void on_quit() override {
    Watched& kept = watched();
    const MutexLock lock(kept.mutex);
    for (metadb_handle_ptr& track : kept.played) {
      track.release();
    }
    for (metadb_handle_ptr& track : kept.coming) {
      track.release();
    }
    kept.current.release();
    kept.played_count = 0;
    kept.coming_count = 0;
    kept.version.fetch_add(1);
  }
};

// The SDK's registration macros expand to code this project's lint rules would reject.
// NOLINTBEGIN
play_callback_static_factory_t<PlaybackWatch> g_playback_watch;
service_factory_single_t<PlaylistWatch> g_playlist_watch;
initquit_factory_t<LetGoAtQuit> g_let_go_at_quit;
// NOLINTEND

}  // namespace

std::uint64_t neighborhood_version() noexcept {
  return watched().version.load();
}

bool latest_neighborhood(std::uint64_t seen, Neighborhood& out) {
  Watched& kept = watched();
  if (kept.version.load() == seen) {
    return false;
  }
  const MutexLock lock(kept.mutex);
  std::size_t at = 0;
  for (std::size_t played = 0; played < kept.played_count; ++played) {
    out.tracks.at(at++) = kept.played.at((kept.oldest + played) % kMostPlayed);
  }
  out.playing = at;
  if (kept.current.is_valid()) {
    out.tracks.at(at++) = kept.current;
  }
  for (std::size_t coming = 0; coming < kept.coming_count; ++coming) {
    out.tracks.at(at++) = kept.coming.at(coming);
  }
  for (std::size_t gone = at; gone < out.count; ++gone) {
    out.tracks.at(gone).release();
  }
  out.count = at;
  out.version = kept.version.load();
  return true;
}

}  // namespace foc::layout
