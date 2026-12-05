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
#include <thread>
#include <vector>

#include "core/attributes.h"
#include "core/sync.h"

namespace foc {

class VisualiserHost;

class PreviewPresenter {
 public:
  // On `window` (the preview's), showing `copy`'s pictures and feeding it from `stream`,
  // `pictures_per_second` while something plays. `copy` must outlive this, and must not be
  // stopped or started again while this lives (it is fed and read from this thread).
  PreviewPresenter(HWND window FOC_LIFETIMEBOUND, VisualiserHost& copy FOC_LIFETIMEBOUND, visualisation_stream::ptr stream,
                   int pictures_per_second);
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

 private:
  class Graphics;
  void run();
  // The sound played since the last time, given to the copy (on this thread).
  void feed();

  HWND window_;
  VisualiserHost& copy_;
  visualisation_stream::ptr stream_;
  std::chrono::nanoseconds period_;
  Mutex mutex_;
  RECT area_ FOC_GUARDED_BY(mutex_){};
  bool moved_ FOC_GUARDED_BY(mutex_) = false;  // the area changed since the thread looked
  std::atomic<bool> moving_{false};
  std::atomic<double> position_{0.0};
  std::atomic<bool> quitting_{false};
  std::atomic<bool> broken_{false};
  HANDLE wake_ = nullptr;
  std::unique_ptr<Graphics> graphics_;  // made and used on the thread only
  audio_chunk_impl chunk_;
  std::vector<float> samples_;
  double fed_until_ = -1.0;
  std::chrono::steady_clock::time_point last_moved_;
  std::thread thread_;
};

}  // namespace foc
