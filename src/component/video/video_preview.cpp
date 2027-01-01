// "Chromecast preview": the picture that visualizer casting will send, drawn live in
// a foobar2000 window - View > Visualizations > Chromecast preview, or as a panel in
// a layout. It exists so that the layout can be designed and judged on the PC,
// without a device, whatever the output device is.
//
// One drawing path (the user, 2026-12-08: the preview "never should have diverged"): the picture
// is composed by the cast's own composer - Now playing or the Timeline, covers Flat or Cases, as
// Render > Layout says - on a thread of its own (preview/preview_picture.h), and shown in the
// window by DirectComposition. The text lines come from the cast's title-formatting scripts.
//
// foobar2000's UI thread does little: a few times a second it reads what is playing and hands
// it over, places the hosted visualizer's window, and paints the black around the picture when
// the window's size changes. It never draws or waits for a picture. While the window cannot be
// seen, the picture's thread and everything it holds on the graphics card are let go; they are
// made again when it is next shown.
//
// The visualizer's place holds the visualizer chosen from the right-click menu: drawn as the cast
// will (a private copy, its pictures composed in - or, while a cast of it runs, the cast's own),
// or as an ordinary second instance in a child window over the place, as if it had been added to
// a layout; its own right-click menu sets it up, and those settings are kept for the cast to use.
// With none chosen, foobar2000's Spectrum; if it fails to start, the place says so.
#include <SDK/foobar2000.h>

#include <SDK/configStore.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "component/pages/page_ids.h"
#include "component/video/compose/cast_composer.h"
#include "component/video/compose/layout_painter.h"
#include "component/video/layout/layout_choice.h"
#include "component/video/layout/layout_scope.h"
#include "component/video/layout/release_watch.h"
#include "component/video/preview/preview_picture.h"
#include "component/video/preview/ui_cost.h"
#include "component/video/visualizers/visualizer_choices.h"
#include "component/video/visualizers/waveform_bar.h"
#include "core/attributes.h"
#include "core/timing/track_gap.h"
#include "core/video/layout/band_grid.h"
#include "layout_colours.h"
#include "pacing/display_pacer.h"
#include "video_settings.h"
#include "vis_host.h"

namespace foc {
namespace {

constexpr GUID kPreviewGuid = {0x3b1d9c64, 0x7a25, 0x4e8f, {0xa3, 0x16, 0x5c, 0x90, 0x2e, 0x47, 0xd1, 0x8b}};
constexpr const wchar_t* kWindowClass = L"foo_out_chromecast.preview";
// The pacer's message: look at what plays now.
constexpr UINT kPictureMessage = WM_APP + 1;
// The picture's thread makes about 30 pictures a second while something moves (a whole number of
// the display's refreshes apart).
constexpr int kPicturesPerSecond = 30;
// The UI thread looks at what plays this often while playing (the picture's thread runs the
// elapsed time on in between), and twice a second otherwise (enough to notice playback).
constexpr int kLooksPerSecond = 4;
constexpr int kStillLooksPerSecond = 2;

// "As the window fits it", as opposed to a simulated resolution.
constexpr int kFitWindow = 0;
// (A test aid, unlisted: 1 tells the UI thread's cost every ten seconds - preview/ui_cost.h.)
constexpr const char* kUiCostKey = "foo_out_chromecast.video.preview_ui_cost";

using layout::wide;
using video_settings::kAsCastKey;
using video_settings::kVisualiserKey;

std::string settings_key(const GUID& element) {
  return video_settings::element_settings_key(element);
}

struct ElementChoice {
  GUID id{};
  std::wstring name;
};

// Every visualisation element installed, except this one: the preview of the cast is
// not something to cast.
std::vector<ElementChoice> list_visualisers() {
  std::vector<ElementChoice> found;
  service_enum_t<ui_element> all;
  service_ptr_t<ui_element> element;
  while (all.next(element)) {
    if (element->get_subclass() != ui_element_subclass_playback_visualisation ||
        element->get_guid() == kPreviewGuid) {
      continue;
    }
    pfc::string8 name;
    element->get_name(name);
    found.push_back(ElementChoice{.id = element->get_guid(),
                                  .name = wide(std::string_view(name.c_str(), name.length()))});
  }
  std::ranges::sort(found, {}, &ElementChoice::name);
  return found;
}

// Another component's element shown inside ours, as a child window.
class Hosted {
 public:
  Hosted() = default;
  ~Hosted() {
    close();
    if (callback_.is_valid()) {
      callback_->orphan();  // an element still holding it now talks to nobody
    }
  }
  Hosted(const Hosted&) = delete;
  Hosted& operator=(const Hosted&) = delete;
  Hosted(Hosted&&) = delete;
  Hosted& operator=(Hosted&&) = delete;

  // Makes an instance of the element as a child of `parent`, with the settings it
  // was last left with. False if it cannot be made.
  bool start(HWND parent, const GUID& which) {
    close();
    try {
      service_ptr_t<ui_element> element;
      if (!ui_element::g_find(element, which)) {
        return false;
      }
      ui_element_config::ptr settings = element->get_default_configuration();
      const fb2k::memBlockRef stored = fb2k::configStore::get()->getConfigBlob(settings_key(which).c_str());
      if (stored.is_valid() && stored->size() > 0) {
        settings = ui_element_config::g_create(which, stored->data(), stored->size());
      }
      instance_ = element->instantiate(parent, settings, callback());
      id_ = which;
      kept_.reset();
    } catch (const std::exception&) {
      instance_.release();
    }
    return instance_.is_valid();
  }

  // The element changes its settings itself (its own menu or dialog) and tells nobody:
  // looked at now and then, and kept when they differ from those last seen - a running
  // cast's copy of the element then takes them over (element_settings_revision).
  void keep_changes() {
    if (instance_.is_empty()) {
      return;
    }
    try {
      const ui_element_config::ptr settings = instance_->get_configuration();
      if (!settings.is_valid()) {
        return;
      }
      const std::span<const std::byte> now(static_cast<const std::byte*>(settings->get_data()),
                                           settings->get_data_size());
      if (kept_ && std::ranges::equal(now, *kept_)) {
        return;
      }
      const bool changed = kept_.has_value();  // (the first look: as it started)
      kept_.emplace(now.begin(), now.end());
      if (changed) {
        fb2k::configStore::get()->setConfigBlob(settings_key(id_).c_str(), settings->get_data(),
                                                settings->get_data_size());
        video_settings::element_settings_revision().fetch_add(1);
      }
    } catch (const std::exception&) {
      kept_.reset();  // its settings could not be read: looked at again next time
    }
  }

  // Remembers the element's settings and takes it down.
  void close() {
    if (instance_.is_empty()) {
      return;
    }
    try {
      const ui_element_config::ptr settings = instance_->get_configuration();
      if (settings.is_valid()) {
        fb2k::configStore::get()->setConfigBlob(settings_key(id_).c_str(), settings->get_data(),
                                                settings->get_data_size());
      }
    } catch (const std::exception&) {
      id_ = pfc::guid_null;  // its settings could not be read: the earlier ones stay
    }
    HWND window = instance_->get_wnd();
    if (window != nullptr && IsWindow(window) != 0) {
      DestroyWindow(window);
    }
    instance_.release();
    placed_ = RECT{};
  }

  // Moves it to `area` of the parent window, if it is not there already.
  void place(const RECT& area) {
    if (instance_.is_empty() || EqualRect(&area, &placed_) != 0) {
      return;
    }
    placed_ = area;
    SetWindowPos(instance_->get_wnd(), nullptr, area.left, area.top, area.right - area.left,
                 area.bottom - area.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  }

 private:
  using Receiver = LayoutColours;

  using Callback = ui_element_instance_callback_impl<ui_element_instance_callback_receiver>;
  // The object the element holds on to; it passes questions on to `receiver_`.
  ui_element_instance_callback_ptr callback() {
    if (callback_.is_empty()) {
      callback_ = fb2k::service_new<Callback>(&receiver_);
    }
    return callback_;
  }

  Receiver receiver_;
  service_ptr_t<Callback> callback_;
  ui_element_instance_ptr instance_;
  GUID id_{};
  RECT placed_{};
  std::optional<std::vector<std::byte>> kept_;  // its settings as last seen (keep_changes)
};

class Preview {
 public:
  explicit Preview(HWND window FOC_LIFETIMEBOUND)
      : window_(window),
        pacer_(std::make_unique<DisplayPacer>(window, kPictureMessage, kStillLooksPerSecond)),
        places_seen_(visualizers::places_saved()),
        chosen_(visualizers::in_use()) {
    choice_ = visualizers::layout_for(chosen_);  // (the visualizer's own place in it, if it has one)
    const auto store = fb2k::configStore::get();
    as_cast_ = store->getConfigBool(kAsCastKey, false);
    try {
      visualisation_manager::get()->create_stream(sound_, 0);
    } catch (const std::exception&) {
      sound_.release();
    }
    // Told when the settings it shares with the cast change, wherever they were changed (Render >
    // Visualizers, Render > Layout, this menu): followed at the next tick (the user, 2026-12-08:
    // "Should have all been linked" - it read them once, when made). Only a flag is set here.
    const std::span<const char* const> layout_keys = layout::layout_keys();
    notes_.reserve(layout_keys.size() + 1);
    notes_.push_back(store->addNotify(kVisualiserKey, [this] { visualiser_told_.store(true); }));
    for (const char* key : layout_keys) {
      notes_.push_back(store->addNotify(key, [this] { layout_told_.store(true); }));
    }
  }
  ~Preview() { restart_hosted(); }
  Preview(const Preview&) = delete;
  Preview& operator=(const Preview&) = delete;
  Preview(Preview&&) = delete;
  Preview& operator=(Preview&&) = delete;

  [[nodiscard]] preview::UiCost& ui_cost() noexcept FOC_LIFETIMEBOUND { return ui_cost_; }

  [[nodiscard]] int height() const noexcept { return height_; }
  void set_height(int height) {
    height_ = height;
    restart_hosted();  // composed at another size from now on (the copy drawing for it)
  }

  [[nodiscard]] GUID chosen() const noexcept { return chosen_; }
  // Chooses the visualiser shown (and cast).
  void choose(const GUID& visualiser) {
    chosen_ = visualiser;
    fb2k::configStore::get()->setConfigGUID(kVisualiserKey, visualiser);
    choice_ = visualizers::layout_for(chosen_);  // (its own place in the picture, if it has one)
    restart_hosted();
  }

  [[nodiscard]] bool as_cast() const noexcept { return as_cast_; }
  // Chooses how the visualiser is drawn: as an ordinary second instance in a child
  // window, or - as the cast will - by a private copy whose pictures are composed in.
  void set_as_cast(bool as_cast) {
    as_cast_ = as_cast;
    fb2k::configStore::get()->setConfigBool(kAsCastKey, as_cast);
    restart_hosted();
  }

  // The layout as kept now (Render > Layout, or this menu): when it changed, the picture takes it in
  // place where it can (layout_scope.h), as the cast's does - its covers and visualizer kept; else it
  // is made again for it, with its visualizer. A waveform hosted for the bar, if its look or size
  // changed, is started again with the rest.
  void look_at_layout() {
    const layout::LayoutChoice kept = visualizers::layout_for(chosen_);
    if (kept == choice_) {
      return;
    }
    const layout::LayoutChoice was = std::exchange(choice_, kept);
    if (picture_ != nullptr && layout::in_place(layout::layout_parts(was, kept)) && same_wave(was, kept)) {
      picture_->relayout(kept);
      RECT area{};
      GetClientRect(window_, &area);
      place_children(SIZE{.cx = area.right, .cy = area.bottom});  // (a visualizer's own window moved)
      return;
    }
    restart_hosted();
  }

  // The bar's waveform the same in both: hosted in both or neither, at the same size.
  [[nodiscard]] bool same_wave(const layout::LayoutChoice& was, const layout::LayoutChoice& now) const {
    const auto hosted = [](const layout::LayoutChoice& choice) {
      return choice.layout_c() && choice.bar_look == video::layout::BarLook::Waveform;
    };
    if (hosted(was) != hosted(now)) {
      return false;
    }
    if (!hosted(now)) {
      return true;
    }
    RECT area{};
    GetClientRect(window_, &area);
    const SIZE size = preview::picture_size(height_, SIZE{.cx = area.right, .cy = area.bottom});
    const auto width = static_cast<std::uint32_t>(size.cx);
    const auto height = static_cast<std::uint32_t>(size.cy);
    const SIZE before = CastComposer::bar_size(width, height, was.shape());
    const SIZE after = CastComposer::bar_size(width, height, now.shape());
    return before.cx == after.cx && before.cy == after.cy;
  }

  // One tick of the timer: hand over what is playing; start the picture if it is not running.
  void tick(HWND window) {
    refresh_layout_accent();  // the theme may have changed
    follow_settings();
    if (IsWindowVisible(window) == 0 || IsIconic(GetAncestor(window, GA_ROOT)) != 0) {
      // Nobody can see it: no work, and nothing held on the graphics card.
      pacer_->set_rate(kStillLooksPerSecond);
      if (hosted_tried_) {
        restart_hosted();
      }
      return;
    }
    if (const auto now = std::chrono::steady_clock::now();
        now - settings_looked_at_ >= kLookAtSettingsEvery) {
      settings_looked_at_ = now;
      visualiser_.keep_changes();
    }
    host_elements(window);
    const bool moving = hand_over();
    pacer_->set_rate(moving ? kLooksPerSecond : kStillLooksPerSecond);
  }

  // Only the black around the picture (its thread shows the picture), or why there is none.
  void paint(HWND window) {
    constexpr COLORREF kDim = RGB(0x8A, 0x91, 0xA0);
    constexpr int kInset = 16;
    PAINTSTRUCT state{};
    HDC dc = BeginPaint(window, &state);
    RECT client{};
    GetClientRect(window, &client);
    FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    if (picture_ != nullptr && !picture_->working()) {
      const std::wstring why = picture_->problem();
      InflateRect(&client, -kInset, -kInset);
      SetBkMode(dc, TRANSPARENT);
      SetTextColor(dc, kDim);
      SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
      DrawTextW(dc, why.c_str(), static_cast<int>(why.size()), &client,
                DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    }
    EndPaint(window, &state);
  }

  void resize(UINT width, UINT height) {
    const SIZE client{.cx = static_cast<LONG>(width), .cy = static_cast<LONG>(height)};
    if (picture_ != nullptr) {
      picture_->set_client(client);
    }
    place_children(client);
    InvalidateRect(window_, nullptr, FALSE);
  }

 private:
  // What foobar2000 told of the shared settings since the last tick: the visualizer chosen, the
  // layout. (Its own choices come back this way too, and change nothing.)
  void follow_settings() {
    if (visualiser_told_.exchange(false)) {
      const GUID kept = visualizers::in_use();
      if (kept != chosen_) {
        chosen_ = kept;
        choice_ = visualizers::layout_for(chosen_);
        restart_hosted();
      }
    }
    // (A visualizer's own place saved, Render > Visualizers: the layout as it is for this one now.)
    const std::uint64_t places = visualizers::places_saved();
    if (layout_told_.exchange(false) || places != places_seen_) {
      places_seen_ = places;
      look_at_layout();
    }
  }

  // Starts the picture, and the visualizer that stands in it: once each time the window comes
  // into view. A visualizer that cannot be started leaves its place empty, said why.
  void host_elements(HWND window) {
    if (hosted_tried_) {
      return;
    }
    hosted_tried_ = true;
    RECT area{};
    GetClientRect(window, &area);
    const SIZE client{.cx = area.right, .cy = area.bottom};
    preview::PictureSetup setup{.choice = choice_,
                                .stream = sound_,
                                .problem = {},
                                .copy = nullptr,
                                .window = window,
                                .client = client,
                                .visualizer = chosen_,
                                .height = height_,
                                .pictures_per_second = kPicturesPerSecond,
                                .place = preview::Place::Empty};
    if (chosen_ != pfc::guid_null && (as_cast_ || choice_.visual_whole())) {
      // Drawn as the cast will: at the size of its place in the picture. (The whole picture under the
      // layout can only be drawn so: a window of its own would lie over the layout.)
      const SIZE size = preview::picture_size(height_, client);
      const SIZE place = CastComposer::visualiser_size(static_cast<std::uint32_t>(size.cx),
                                                       static_cast<std::uint32_t>(size.cy), choice_);
      offline_.start(chosen_, place.cx, place.cy);  // (told the track on the picture's thread)
      setup.place = preview::Place::Copy;
      setup.copy = &offline_;
    } else if (chosen_ != pfc::guid_null) {
      if (visualiser_.start(window, chosen_)) {
        setup.place = preview::Place::Window;
      } else {
        setup.problem = L"The chosen visualizer could not be started.";
      }
    } else {
      setup.problem = L"No visualizer chosen (right-click), and foobar2000's Spectrum is not installed.";
    }
    host_wave(client, setup);
    setup.playing = read_playing();  // (its first picture shows the track, not "Nothing is playing")
    picture_ = std::make_unique<preview::PreviewPicture>(std::move(setup));
    place_children(client);
    InvalidateRect(window, nullptr, FALSE);
  }

  // The seek bar's waveform (Layout: Bar style, Waveform), hosted as the cast's is: at the bar's size in
  // the picture. None installed: the bar is drawn.
  void host_wave(SIZE client, preview::PictureSetup& setup) {
    if (!choice_.layout_c() || choice_.bar_look != video::layout::BarLook::Waveform) {
      return;
    }
    const std::optional<GUID> element = visualizers::installed_waveform_bar();
    if (!element) {
      return;
    }
    const SIZE size = preview::picture_size(height_, client);
    const SIZE bar = CastComposer::bar_size(static_cast<std::uint32_t>(size.cx),
                                            static_cast<std::uint32_t>(size.cy), choice_.shape());
    wave_.start(*element, bar.cx, bar.cy, kPicturesPerSecond);
    setup.wave = &wave_;
    setup.wave_element = *element;
    setup.wave_size = bar;
  }

  // Takes the picture and the visualizer down; they are started again at the next tick.
  void restart_hosted() {
    picture_.reset();  // (before the copies it feeds and reads are stopped)
    visualiser_.close();
    offline_.stop();
    wave_.stop();
    hosted_tried_ = false;
  }

  // What is playing, to the picture's thread. True if it moves (playing, not paused).
  bool hand_over() {
    const preview::Playing playing = read_playing();
    if (picture_ != nullptr) {
      picture_->set_playing(playing);
    }
    return playing.playing && !playing.paused;
  }

  // What is playing, as the picture is to show it: between two tracks of a skip, the one a Next goes
  // to or the one before (core/timing/track_gap.h).
  preview::Playing read_playing() {
    const playback_control::ptr playback = playback_control::get();
    preview::Playing playing;
    playing.playing = playback->is_playing();
    playing.paused = playing.playing && playback->is_paused();
    if (playing.playing) {
      playing.position = playback->playback_get_position();
      playing.read_at = std::chrono::steady_clock::now();
      playing.length = playback->playback_get_length();
    }
    const bool named = playback->get_now_playing(playing.track);
    if (named) {
      named_ = playing.track;
      named_position_ = playing.position;
      named_length_ = playing.length;
    } else {
      playing.track.release();
      std::optional<std::chrono::steady_clock::duration> skipping_for;
      if (skipping_since_.has_value()) {
        skipping_for = std::chrono::steady_clock::now() - *skipping_since_;
      }
      switch (track_gap::shown(track_gap::Moment{.playing = playing.playing,
                                                 .skipping_for = skipping_for,
                                                 .next_known = next_.is_valid(),
                                                 .before_known = named_.is_valid()})) {
        case track_gap::Shown::Next:
          playing.track = next_;
          playing.position = 0.0;
          playing.length = std::max(0.0, next_->get_length());
          break;
        case track_gap::Shown::Before:
          playing.track = named_;
          playing.position = named_position_;
          playing.length = named_length_;
          break;
        case track_gap::Shown::Named:
        case track_gap::Shown::Nothing:
          break;
      }
    }
    return playing;
  }

  // ---- foobar2000's word as playback changes (PlaybackNews), on its main thread as all of this is

  // A stop: to start another track (a skip, its track not named yet), or for good.
  void playback_stopped(play_control::t_stop_reason reason) {
    if (reason == play_control::stop_reason_starting_another) {
      if (!skipping_since_.has_value()) {
        next_.release();
      }
      skipping_since_ = std::chrono::steady_clock::now();  // (a skip again: the hold from there)
      return;
    }
    skipping_since_.reset();
    next_.release();
    named_.release();
    tell_now();
  }

  // A start. After a stop to start another track: a Next goes to the track after the one playing (or
  // after where an earlier Next of this skip went), if it is known ahead; any other start, to a track
  // not known here (the one before stays shown).
  void playback_starting(play_control::t_track_command command) {
    if (!skipping_since_.has_value()) {
      return;
    }
    if (command != play_control::track_command_next) {
      next_.release();
      return;
    }
    (void)layout::latest_neighborhood(around_.version, around_);
    const metadb_handle_ptr from = next_.is_valid() ? next_ : named_;
    const std::optional<std::size_t> to = track_gap::next_after(
        std::span<const metadb_handle_ptr>(around_.tracks.data(), around_.count), around_.playing, from);
    if (to.has_value()) {
      next_ = around_.tracks.at(*to);
    } else {
      next_.release();
    }
    tell_now();
  }

  // A track named: the skip is over.
  void playback_named() {
    skipping_since_.reset();
    next_.release();
    tell_now();
  }

  // The picture told now, not at the next tick (up to a quarter of a second later).
  void tell_now() {
    if (picture_ != nullptr) {
      (void)hand_over();
    }
  }

  class PlaybackNews : public play_callback_impl_base {
   public:
    explicit PlaybackNews(Preview& preview FOC_LIFETIMEBOUND)
        : play_callback_impl_base(static_cast<unsigned>(flag_on_playback_starting) |
                                  static_cast<unsigned>(flag_on_playback_new_track) |
                                  static_cast<unsigned>(flag_on_playback_stop)),
          preview_(preview) {}
    void on_playback_starting(play_control::t_track_command command, bool /*paused*/) override {
      preview_.playback_starting(command);
    }
    void on_playback_new_track(metadb_handle_ptr /*track*/) override { preview_.playback_named(); }
    void on_playback_stop(play_control::t_stop_reason reason) override { preview_.playback_stopped(reason); }

   private:
    Preview& preview_;
  };

  // The hosted visualizer's window over its place in the picture, as the window fits it.
  void place_children(SIZE client) {
    const RECT picture = preview::fitted(client);
    const video::layout::Box area = video::layout::visualiser_area(choice_.shape());
    const float scale = static_cast<float>(picture.right - picture.left) / video::layout::kCanvasWidth;
    visualiser_.place(RECT{.left = picture.left + std::lround(area.left * scale),
                           .top = picture.top + std::lround(area.top * scale),
                           .right = picture.left + std::lround(area.right * scale),
                           .bottom = picture.top + std::lround(area.bottom * scale)});
  }

  preview::UiCost ui_cost_{fb2k::configStore::get()->getConfigInt(kUiCostKey, 0) != 0};
  HWND window_;
  std::unique_ptr<DisplayPacer> pacer_;  // the looks' moments
  layout::LayoutChoice choice_;          // the layout the picture is made for
  std::uint64_t places_seen_ = 0;        // visualizers::places_saved as last looked at
  visualisation_stream::ptr sound_;      // fed to the private copy
  int height_ = kFitWindow;
  GUID chosen_{};  // the visualiser to host (visualizers::in_use); null: none
  Hosted visualiser_;
  static constexpr std::chrono::seconds kLookAtSettingsEvery{1};
  std::chrono::steady_clock::time_point settings_looked_at_;
  bool hosted_tried_ = false;  // whether they have been started since the window came into view
  // Drawing the visualiser as the cast will: by a private copy, fed by the picture's thread.
  bool as_cast_ = false;
  VisualiserHost offline_;
  VisualiserHost wave_;  // the seek bar's waveform (host_wave)
  // The picture, made on its own thread (declared after the copies: let go before it).
  std::unique_ptr<preview::PreviewPicture> picture_;
  // Set when foobar2000 tells of a change (follow_settings).
  std::atomic<bool> visualiser_told_{false};
  std::atomic<bool> layout_told_{false};
  std::vector<fb2k::objRef> notes_;  // the subscriptions (last: ended first, before what they set)
  // A skip (hand_over): since when, with no track named since; the track last named, where it was
  // then and its length; where the skip's Next goes, if known; the tracks around (copied into).
  std::optional<std::chrono::steady_clock::time_point> skipping_since_;
  metadb_handle_ptr named_;
  double named_position_ = 0.0;
  double named_length_ = 0.0;
  metadb_handle_ptr next_;
  layout::Neighborhood around_;
  // Told of playback changes (the very last: ended first, before what it sets).
  std::unique_ptr<PlaybackNews> news_ = std::make_unique<PlaybackNews>(*this);
};

// What the right-click menu offers. The output is 1080p, so nothing larger can show
// more.
struct SizeChoice {
  int height;
  const wchar_t* label;
  bool available;
};
constexpr std::array<SizeChoice, 5> kSizes{
    SizeChoice{.height = kFitWindow, .label = L"Sharp (fit to window)", .available = true},
    SizeChoice{.height = 2160, .label = L"As 2160p", .available = false},
    SizeChoice{.height = 1080, .label = L"As 1080p", .available = true},
    SizeChoice{.height = 720, .label = L"As 720p", .available = true},
    SizeChoice{.height = 480, .label = L"As 480p", .available = true}};

Preview* preview_of(HWND window) {
  // The window's own slot.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr)
  return reinterpret_cast<Preview*>(GetWindowLongPtrW(window, GWLP_USERDATA));
}

// The picture's settings changed for a cast that sends it: the cast does the least that works
// (settings_scope.h) - another visualizer swapped in, the layout made again in place.
void switch_cast_visualiser(bool affects_cast) {
  if (affects_cast) {
    cast_settings_changed();
  }
}

// A change that affects what is cast applies at once: if the Chromecast output is
// playing, its stream is started again where it is (a seek to the same place), and
// the new stream follows the new settings. A moment of silence, then sound - and
// picture - again. Does nothing unless `affects_cast`.
void restart_cast_stream(bool affects_cast) {
  if (affects_cast) {
    restart_stream_in_place();
  }
}

// The menu's sections (the user, 2026-12-08): fewer than this many choices are a titled section of
// the menu itself, this many or more a submenu - no needless nesting.
constexpr std::size_t kInlineBelow = 8;

// A section's title: a row that cannot be chosen (Windows menus have no headings), after a
// separator unless it is the first.
void add_title(HMENU menu, const wchar_t* title) {
  if (GetMenuItemCount(menu) > 0) {
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  }
  AppendMenuW(menu, MF_STRING | MF_DISABLED, 0, title);
}

// One of a section's choices: a dot (a radio mark) when it is the one chosen.
void add_choice(HMENU menu, std::size_t id, const wchar_t* label, bool chosen, bool enabled) {
  AppendMenuW(menu, MF_STRING | (enabled ? MF_ENABLED : MF_GRAYED), id, label);
  if (chosen) {
    const auto number = static_cast<UINT>(id);
    CheckMenuRadioItem(menu, number, number, number, MF_BYCOMMAND);
  }
}

// A switch: a check mark when on.
void add_switch(HMENU menu, std::size_t id, const wchar_t* label, bool on) {
  AppendMenuW(menu, MF_STRING | (on ? MF_CHECKED : MF_UNCHECKED), id, label);
}

// A section of `count` choices: titled in the menu itself, or (kInlineBelow or more) a submenu
// under its title. Returns the menu its choices go in.
HMENU add_section(HMENU menu FOC_LIFETIMEBOUND, const wchar_t* title, std::size_t count) {
  if (count < kInlineBelow) {
    add_title(menu, title);
    return menu;
  }
  HMENU submenu = CreatePopupMenu();
  if (submenu == nullptr) {
    add_title(menu, title);
    return menu;
  }
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  // (The submenu goes with the menu: DestroyMenu destroys both.)
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(submenu), title);
  return submenu;
}

// The layout as the menu changes it: kept, and a playing cast restarted where it is to take it
// (as the Layout page's Apply does). Nothing if it is the same.
void change_layout(const layout::LayoutChoice& before, const layout::LayoutChoice& after) {
  if (after == before) {
    return;
  }
  layout::save_layout_choice(after);
  switch_cast_visualiser(video_settings::send_picture());
}

void show_menu(HWND window, Preview& preview, POINT at) {
  constexpr std::size_t kNowPlaying = 80;
  constexpr std::size_t kTimeline = 81;
  constexpr std::size_t kTextBeside = 82;
  constexpr std::size_t kTextOver = 83;
  constexpr std::size_t kFlat = 84;
  constexpr std::size_t kCases = 85;
  constexpr std::size_t kLayoutSettings = 86;
  constexpr std::size_t kSendPicture = 98;
  constexpr std::size_t kAsCast = 99;
  constexpr std::size_t kFirstVisualiser = 100;  // menu numbers from here choose a visualiser
  HMENU menu = CreatePopupMenu();
  if (menu == nullptr) {
    return;
  }
  const layout::LayoutChoice kept = layout::layout_choice();
  const bool timeline = kept.timeline;
  add_title(menu, L"Layout");
  add_choice(menu, kNowPlaying, L"Now playing", !timeline, true);
  add_choice(menu, kTimeline, L"Timeline", timeline, true);
  add_title(menu, L"Text");
  const bool fill = kept.place == video::layout::CoverPlace::Fill;  // (always over)
  add_choice(menu, kTextBeside, L"Beside", !kept.text_on_cover(), timeline && !fill);
  add_choice(menu, kTextOver, L"Over", kept.text_on_cover(), timeline && !fill);
  add_title(menu, L"Covers");
  add_choice(menu, kFlat, L"Flat", !kept.cases, timeline);
  add_choice(menu, kCases, L"Cases", kept.cases, timeline);
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kLayoutSettings, L"Layout settings…");

  const std::vector<ElementChoice> visualisers = list_visualisers();
  HMENU section = add_section(menu, L"Visualizer", visualisers.size());
  for (std::size_t index = 0; index < visualisers.size(); ++index) {
    add_choice(section, kFirstVisualiser + index, visualisers.at(index).name.c_str(),
               preview.chosen() == visualisers.at(index).id, true);
  }
  add_switch(menu, kAsCast, L"Draw the visualizer as the cast will (private copy)", preview.as_cast());

  section = add_section(menu, L"Size", kSizes.size());
  for (std::size_t index = 0; index < kSizes.size(); ++index) {
    const SizeChoice& choice = kSizes.at(index);
    add_choice(section, index + 1, choice.label, choice.height == preview.height(), choice.available);
  }

  add_title(menu, L"Cast");
  add_switch(menu, kSendPicture, L"Send the visualizer's picture to the Chromecast",
             video_settings::send_picture());
  const auto chosen = static_cast<std::size_t>(
      TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, window, nullptr));
  DestroyMenu(menu);
  const bool was_sent = video_settings::send_picture();
  layout::LayoutChoice changed = kept;
  if (chosen >= kNowPlaying && chosen <= kCases) {
    changed.timeline = chosen == kTimeline || (chosen != kNowPlaying && changed.timeline);
    changed.text_over = chosen == kTextOver || (chosen != kTextBeside && changed.text_over);
    changed.cases = chosen == kCases || (chosen != kFlat && changed.cases);
    change_layout(kept, changed);
    preview.look_at_layout();  // (at once; a change made elsewhere is told: follow_settings)
  } else if (chosen == kLayoutSettings) {
    ui_control::get()->show_preferences(pages::kLayoutPage);
  } else if (chosen >= kFirstVisualiser && chosen - kFirstVisualiser < visualisers.size()) {
    preview.choose(visualisers.at(chosen - kFirstVisualiser).id);
    switch_cast_visualiser(was_sent);
  } else if (chosen == kSendPicture) {
    video_settings::set_send_picture(!was_sent);
    restart_cast_stream(true);
  } else if (chosen == kAsCast) {
    preview.set_as_cast(!preview.as_cast());
  } else if (chosen > 0 && chosen <= kSizes.size()) {
    preview.set_height(kSizes.at(chosen - 1).height);
  }
  InvalidateRect(window, nullptr, FALSE);
}

// (A test aid: posted to the preview, it chooses the next visualizer as its menu would -
// the sandbox's scripts switch with it, no menu needed. Registered by name:
// "foo_out_chromecast.preview.next_visualizer"; wParam 1: the previous one.)
UINT next_visualizer_message() {
  static const UINT message = RegisterWindowMessageW(L"foo_out_chromecast.preview.next_visualizer");
  return message;
}

void choose_next_visualizer(Preview& preview, bool previous) {
  const std::vector<ElementChoice> visualisers = list_visualisers();
  if (visualisers.empty()) {
    return;
  }
  // Each in the menu's order (none chosen: from the first).
  std::size_t now = visualisers.size() - 1;
  for (std::size_t index = 0; index < visualisers.size(); ++index) {
    if (visualisers.at(index).id == preview.chosen()) {
      now = index;
    }
  }
  const std::size_t count = visualisers.size();
  const std::size_t next = previous ? (now + count - 1) % count : (now + 1) % count;
  const bool was_sent = video_settings::send_picture();
  preview.choose(visualisers.at(next).id);
  switch_cast_visualiser(was_sent);
}

LRESULT CALLBACK window_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  Preview* preview = preview_of(window);
  if (message == next_visualizer_message() && message != 0) {
    if (preview != nullptr) {
      choose_next_visualizer(*preview, wparam == 1);
      InvalidateRect(window, nullptr, FALSE);
    }
    return 0;
  }
  switch (message) {
    case kPictureMessage:
      if (preview != nullptr) {
        const preview::UiCost::Timed timed(preview->ui_cost());
        preview->tick(window);
        UpdateWindow(window);  // painted now, just after the refresh, not later
      }
      return 0;
    case WM_SIZE:
      if (preview != nullptr) {
        preview->resize(LOWORD(lparam), HIWORD(lparam));
        InvalidateRect(window, nullptr, FALSE);
      }
      return 0;
    case WM_ERASEBKGND:
      return 1;  // paint() covers everything
    case WM_PAINT:
      if (preview != nullptr) {
        const preview::UiCost::Timed timed(preview->ui_cost());
        preview->paint(window);
        return 0;
      }
      break;
    case WM_CONTEXTMENU:
      if (preview != nullptr) {
        POINT at{.x = static_cast<short>(LOWORD(lparam)), .y = static_cast<short>(HIWORD(lparam))};
        if (at.x == -1 && at.y == -1) {  // from the keyboard: at the window's corner
          at = POINT{.x = 0, .y = 0};
          ClientToScreen(window, &at);
        }
        show_menu(window, *preview, at);
        return 0;
      }
      break;
    default:
      break;
  }
  return DefWindowProcW(window, message, wparam, lparam);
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

// The SDK's service classes and registration macros expand to code this project's
// lint rules would reject.
// NOLINTBEGIN
class PreviewInstance : public ui_element_instance {
 public:
  PreviewInstance(HWND parent, ui_element_instance_callback_ptr callback) : callback_(callback) {
    register_window_class();
    RECT area{};
    GetClientRect(parent, &area);
    window_ = CreateWindowExW(0, kWindowClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, area.right,
                              area.bottom, parent, nullptr, core_api::get_my_instance(), nullptr);
    if (window_ != nullptr) {
      preview_ = std::make_unique<Preview>(window_);
      SetWindowLongPtrW(window_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(preview_.get()));
    }
  }
  ~PreviewInstance() {
    if (window_ != nullptr && IsWindow(window_) != 0) {
      SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
      DestroyWindow(window_);
    }
  }

  HWND get_wnd() override { return window_; }
  void set_configuration(ui_element_config::ptr) override {}
  ui_element_config::ptr get_configuration() override {
    return ui_element_config::g_create_empty(kPreviewGuid);
  }
  GUID get_guid() override { return kPreviewGuid; }
  GUID get_subclass() override { return ui_element_subclass_playback_visualisation; }

 private:
  ui_element_instance_callback_ptr callback_;
  HWND window_ = nullptr;
  std::unique_ptr<Preview> preview_;
};

class PreviewElement : public ui_element_v2 {
 public:
  GUID get_guid() override { return kPreviewGuid; }
  GUID get_subclass() override { return ui_element_subclass_playback_visualisation; }
  void get_name(pfc::string_base& out) override { out = "Chromecast preview"; }
  ui_element_instance_ptr instantiate(HWND parent, ui_element_config::ptr,
                                      ui_element_instance_callback_ptr callback) override {
    return fb2k::service_new<PreviewInstance>(parent, callback);
  }
  ui_element_config::ptr get_default_configuration() override {
    return ui_element_config::g_create_empty(kPreviewGuid);
  }
  ui_element_children_enumerator_ptr enumerate_children(ui_element_config::ptr) override { return nullptr; }
  bool get_description(pfc::string_base& out) override {
    out =
        "Shows the picture that visualizer casting will send to a Chromecast: cover, text, progress and a "
        "visualizer.";
    return true;
  }
  t_uint32 get_flags() override { return KFlagsVisualisation; }
  bool bump() override { return false; }
  bool get_popup_specs(ui_size& size, pfc::string_base& title) override {
    size = ui_size{960, 540};
    title = "Chromecast preview";
    return true;
  }
};

service_factory_single_t<PreviewElement> g_preview_element;
// NOLINTEND

}  // namespace
}  // namespace foc
