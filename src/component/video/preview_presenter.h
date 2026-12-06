// The Chromecast preview's picture "as the cast will" shown from a thread of ours: the private
// copy of the visualizer fed its sound there, and its pictures put in a DirectComposition
// visual over their place in the preview - the compositor scaling them - so that foobar2000's
// UI thread does nothing a picture; it repaints the layout around them only when that
// changes. Measured before (2026-12-05, sandbox, the Spectrogram): the preview drawing as the
// cast will took ~110 M cycles a second of the UI thread, 30 pictures a second.
#pragma once

#include <SDK/foobar2000.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "core/attributes.h"
#include "core/sync.h"

namespace foc {

class DisplayPacer;
class VisualiserHost;
struct HostedFrame;

class PreviewPresenter {
 public:
  // On `window` (the preview's), showing `copy`'s pictures and feeding it from `stream`,
  // `pictures_per_second` while something plays - or, while a cast of `visualizer` runs, the
  // cast's own pictures (CastTap: one instance), the copy idle meanwhile. `copy` must
  // outlive this, and must not be stopped or started again while this lives (it is fed and
  // read from this thread).
  PreviewPresenter(HWND window FOC_LIFETIMEBOUND, VisualiserHost& copy FOC_LIFETIMEBOUND, visualisation_stream::ptr stream,
                   int pictures_per_second, const GUID& visualizer);
  // Stops the thread and takes the visual down.
  ~PreviewPresenter();
  PreviewPresenter(const PreviewPresenter&) = delete;
  PreviewPresenter& operator=(const PreviewPresenter&) = delete;
  PreviewPresenter(PreviewPresenter&&) = delete;
  PreviewPresenter& operator=(PreviewPresenter&&) = delete;

  // Where the pictures go, in the window's pixels (the UI thread, as it paints).
  void place(const RECT& area) FOC_EXCLUDES(mutex_);
  // What is playing: moving (pictures at the full rate) or not (a few, the copy idling once
  // still for a while), and the track's position (the UI thread, as it looks).
  void set_playing(bool moving, double position) noexcept;
  // False once DirectComposition could not be set up: the preview then draws the pictures
  // itself, as before.
  [[nodiscard]] bool working() const noexcept { return !broken_.load(); }
  // While the cast's own pictures are shown: how far ahead of what the device plays they
  // are, in seconds (negative: not known yet). None while the copy's are shown.
  [[nodiscard]] std::optional<double> tapped_ahead() const noexcept;

 private:
  class Graphics;
  void run();
  // The sound played since the last time, given to the copy (on this thread).
  void feed();
  void pace(bool moving);
  [[nodiscard]] RECT take_area(bool& moved) FOC_EXCLUDES(mutex_);
  void choose_source(const RECT& area);
  [[nodiscard]] bool take_picture(std::uint64_t& shown, HostedFrame& picture);
  // A picture shown at the moment `period` after `last` (which it moves on), for the summary.
  void note_shown(bool moving, std::chrono::nanoseconds period, std::chrono::steady_clock::time_point& last);

  HWND window_;
  VisualiserHost& copy_;
  GUID visualizer_;
  visualisation_stream::ptr stream_;
  int pictures_per_second_;
  Mutex mutex_;
  RECT area_ FOC_GUARDED_BY(mutex_){};
  bool moved_ FOC_GUARDED_BY(mutex_) = false;  // the area changed since the thread looked
  std::atomic<bool> moving_{false};
  std::atomic<double> position_{0.0};
  std::atomic<bool> quitting_{false};
  std::atomic<bool> broken_{false};
  std::atomic<double> ahead_;  // tapped_ahead(); NaN while the copy's pictures are shown
  HANDLE quit_ = nullptr;  // set once: the thread ends
  HANDLE tick_ = nullptr;  // a picture's moment (the pacer sets it)
  // The pictures' moments, on the display's refreshes: steady, where waits in whole
  // milliseconds made 33 ms into 31 and 47 by turns (the stutter the user saw, 2026-12-05).
  std::unique_ptr<DisplayPacer> pacer_;
  std::unique_ptr<Graphics> graphics_;  // made and used on the thread only
  audio_chunk_impl chunk_;
  std::vector<float> samples_;
  double fed_until_ = -1.0;
  bool tapping_ = false;          // the cast's pictures are shown (this thread)
  std::uint64_t tap_shown_ = 0;   // the number of the cast's picture shown last
  std::chrono::steady_clock::time_point last_moved_;
  // For the summary when it stops: pictures shown while moving, how many came a picture's
  // time or more late, and the longest gap between two.
  std::uint64_t shown_ = 0;
  std::uint64_t late_ = 0;
  std::uint64_t missed_ = 0;  // moments that found no new picture from the copy
  std::chrono::steady_clock::duration longest_{};
  std::thread thread_;
};

}  // namespace foc
