// The playlists, as a visualizer's private copy sees them: there are none.
//
// foobar2000's playlist manager may only be used from its main thread; a copy runs on a
// thread of its own (vis_host.h), and foobar2000 stops itself when a copy calls it there
// (Audio Lens Seekbar registers a playlist callback when it starts, to follow the focused
// track). The cast follows what is playing - which the copy is told separately - so the
// copy is given playlists that hold nothing: it may register callbacks (they are never
// called), every question gets "none", and every change is refused or ignored.
#pragma once

#include <SDK/foobar2000.h>

namespace foc {

// The SDK's interface uses its own naming and parameter conventions throughout.
// NOLINTBEGIN
class StandInPlaylists : public playlist_manager_v6 {
 public:
  static constexpr t_size kNone = ~t_size{0};  // "no such playlist or item"
  // ---- playlist_manager
  t_size get_playlist_count() override { return 0; }
  t_size get_active_playlist() override { return kNone; }
  void set_active_playlist(t_size) override {}
  t_size get_playing_playlist() override { return kNone; }
  void set_playing_playlist(t_size) override {}
  bool remove_playlists(const bit_array&) override { return false; }
  t_size create_playlist(const char*, t_size, t_size) override { return kNone; }
  bool reorder(const t_size*, t_size) override { return false; }
  t_size playlist_get_item_count(t_size) override { return 0; }
  void playlist_enum_items(t_size, enum_items_callback&, const bit_array&) override {}
  t_size playlist_get_focus_item(t_size) override { return kNone; }
  bool playlist_get_name(t_size, pfc::string_base& out) override {
    out.reset();
    return false;
  }
  bool playlist_reorder_items(t_size, const t_size*, t_size) override { return false; }
  bool playlist_remove_items(t_size, const bit_array&) override { return false; }
  void playlist_item_format_title(t_size, t_size, titleformat_hook*, pfc::string_base& out,
                                  const service_ptr_t<titleformat_object>&, titleformat_text_filter*,
                                  playback_control::t_display_level) override {
    out.reset();
  }
  void playlist_set_selection(t_size, const bit_array&, const bit_array&) override {}
  bool playlist_replace_item(t_size, t_size, const metadb_handle_ptr&) override { return false; }
  void playlist_set_focus_item(t_size, t_size) override {}
  t_size playlist_insert_items(t_size, t_size, const pfc::list_base_const_t<metadb_handle_ptr>&,
                               const bit_array&) override {
    return kNone;
  }
  void playlist_ensure_visible(t_size, t_size) override {}
  bool playlist_rename(t_size, const char*, t_size) override { return false; }
  void playlist_undo_backup(t_size) override {}
  bool playlist_undo_restore(t_size) override { return false; }
  bool playlist_redo_restore(t_size) override { return false; }
  bool playlist_is_undo_available(t_size) override { return false; }
  bool playlist_is_redo_available(t_size) override { return false; }
  bool get_playing_item_location(t_size*, t_size*) override { return false; }
  bool playlist_sort_by_format(t_size, const char*, bool) override { return false; }
  void on_files_deleted_sorted(const pfc::list_base_const_t<const char*>&) override {}
  void on_files_moved_sorted(const pfc::list_base_const_t<const char*>&,
                             const pfc::list_base_const_t<const char*>&) override {}
  bool playlist_lock_install(t_size, const service_ptr_t<playlist_lock>&) override { return false; }
  bool playlist_lock_uninstall(t_size, const service_ptr_t<playlist_lock>&) override { return false; }
  bool playlist_lock_is_present(t_size) override { return false; }
  bool playlist_lock_query_name(t_size, pfc::string_base& out) override {
    out.reset();
    return false;
  }
  bool playlist_lock_show_ui(t_size) override { return false; }
  t_uint32 playlist_lock_get_filter_mask(t_size) override { return 0; }
  t_size playback_order_get_count() override { return 1; }
  const char* playback_order_get_name(t_size) override { return "Default"; }
  GUID playback_order_get_guid(t_size) override { return pfc::guid_null; }
  t_size playback_order_get_active() override { return 0; }
  void playback_order_set_active(t_size) override {}
  void queue_remove_mask(const bit_array&) override {}
  void queue_add_item_playlist(t_size, t_size) override {}
  void queue_add_item(metadb_handle_ptr) override {}
  t_size queue_get_count() override { return 0; }
  void queue_get_contents(pfc::list_base_t<t_playback_queue_item>& out) override { out.remove_all(); }
  t_size queue_find_index(const t_playback_queue_item&) override { return kNone; }
  void register_callback(playlist_callback*, unsigned) override {}
  void register_callback(playlist_callback_single*, unsigned) override {}
  void unregister_callback(playlist_callback*) override {}
  void unregister_callback(playlist_callback_single*) override {}
  void modify_callback(playlist_callback*, unsigned) override {}
  void modify_callback(playlist_callback_single*, unsigned) override {}
  bool playlist_execute_default_action(t_size, t_size) override { return false; }

  // ---- playlist_manager_v2
  void playlist_set_property(t_size, const GUID&, stream_reader*, t_size, abort_callback&) override {}
  bool playlist_get_property(t_size, const GUID&, stream_writer*, abort_callback&) override { return false; }
  bool playlist_have_property(t_size, const GUID&) override { return false; }
  bool playlist_remove_property(t_size, const GUID&) override { return false; }
  void playlist_set_runtime_property(t_size, const GUID&, service_ptr_t<service_base>) override {}
  bool playlist_get_runtime_property(t_size, const GUID&, service_ptr_t<service_base>&) override {
    return false;
  }
  bool playlist_have_runtime_property(t_size, const GUID&) override { return false; }
  bool playlist_remove_runtime_property(t_size, const GUID&) override { return false; }

  // ---- playlist_manager_v3
  t_size recycler_get_count() override { return 0; }
  void recycler_get_content(t_size, metadb_handle_list_ref out) override { out.remove_all(); }
  void recycler_get_name(t_size, pfc::string_base& out) override { out.reset(); }
  t_uint32 recycler_get_id(t_size) override { return 0; }
  void recycler_purge(const bit_array&) override {}
  void recycler_restore(t_size) override {}

  // ---- playlist_manager_v4
  void playlist_get_sideinfo(t_size, stream_writer*, abort_callback&) override {}
  t_size create_playlist_ex(const char*, t_size, t_size, metadb_handle_list_cref, stream_reader*,
                            abort_callback&) override {
    return kNone;
  }

  // ---- playlist_manager_v5
  GUID playlist_get_guid(size_t) override { return pfc::guid_null; }
  size_t find_playlist_by_guid(const GUID&) override { return kNone; }

  // ---- playlist_manager_v6
  void set_callback_merit(playlist_callback*, fb2k::callback_merit_t) override {}
  void set_callback_merit(playlist_callback_single*, fb2k::callback_merit_t) override {}
};
// NOLINTEND

}  // namespace foc
