// The Chromecast preview's picture, made the cast's way on a thread of its own: the cast's own
// composer (CastComposer, with layout::LayoutFeed for the Timeline and a cover worker) composes it
// on a device of ours on the first graphics card - where the cast composes when its encoder is
// not a card's; never the discrete card unless Windows lists it first - and it is shown in a
// DirectComposition visual on the preview's window, the compositor fitting it there. One drawing
// path: what the preview shows is what the TV gets, for every layout and cover style.
//
// foobar2000's UI thread only hands over what it reads of the playback, and the window's size;
// it never draws or waits for a picture. This thread runs below normal priority, as the cast's
// picture threads do. In the visualizer's place: the private copy's pictures (or, while a cast of
// that visualizer runs, the cast's own - one instance), fed and read here; or nothing, a hosted
// instance's child window covering it (the visual is not topmost: the window's children stay in
// front of it); or, with no visualizer started, only why.
//
// Before (until 2026-12-08) the preview drew the classic layout itself, on the UI thread
// (Direct2D, 30 pictures a second while playing) - and only the classic layout.
#pragma once

#include <SDK/foobar2000.h>

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include "component/video/layout/layout_choice.h"
#include "core/attributes.h"
#include "core/sync.h"

namespace foc {
class VisualiserHost;
}  // namespace foc

namespace foc::preview {

// How the visualizer's place is filled.
enum class Place : std::uint8_t {
  Empty,   // no visualizer (none could be started): the problem said there
  Window,  // a hosted instance's child window covers it: the layout's ground is left there
  Copy     // the private copy's pictures (or the cast's own, while a cast of it runs)
};

// The picture's place in a window of `client` pixels: 16:9, centered, the rest black.
[[nodiscard]] RECT fitted(SIZE client) noexcept;
// The picture's size: `height` pixels high (a simulated size), or 0 - as the window fits it.
[[nodiscard]] SIZE picture_size(int height, SIZE client) noexcept;

// What foobar2000's UI thread read of the playback (playback_control is the UI thread's only).
struct Playing {
  double position = 0.0;
  std::chrono::steady_clock::time_point read_at;  // when `position` was read
  double length = 0.0;
  metadb_handle_ptr track;
  bool playing = false;
  bool paused = false;
};

struct PictureSetup {
  layout::LayoutChoice choice;
  visualisation_stream::ptr stream;  // the sound: the copy's feed
  std::wstring problem;              // said in the place (Empty); empty: none
  VisualiserHost* copy = nullptr;    // Copy: fed, told and read on the picture's thread
  VisualiserHost* wave = nullptr;    // the seek bar's waveform (Bar style: Waveform), told and read there too
  GUID wave_element{};               // the waveform's element, and its size (started again there: wave)
  SIZE wave_size{};
  HWND window = nullptr;
  SIZE client{};
  Playing playing{};  // as it starts (then set_playing): its first picture knows the track
  GUID visualizer{};  // Copy: the copy's (a cast of it is shown instead: CastTap)
  int height = 0;     // see picture_size
  static constexpr int kPicturesPerSecond = 30;  // a preview, not the stream
  int pictures_per_second = kPicturesPerSecond;
  Place place = Place::Empty;
};

class PreviewPicture {
 public:
  using Clock = std::chrono::steady_clock;

  // Starts the picture's thread. A copy given (and the waveform's) must outlive this, and is the
  // thread's while this lives: fed, told the track and read there - and given back there while
  // the cast's own pictures are shown whole, started again after.
  explicit PreviewPicture(PictureSetup setup);
  // Stops the thread; every graphics object is let go.
  ~PreviewPicture();
  PreviewPicture(const PreviewPicture&) = delete;
  PreviewPicture& operator=(const PreviewPicture&) = delete;
  PreviewPicture(PreviewPicture&&) = delete;
  PreviewPicture& operator=(PreviewPicture&&) = delete;

  // The UI thread, as it looks (nothing allocated: a track's reference is copied).
  void set_playing(const Playing& playing) FOC_EXCLUDES(mutex_);
  void set_client(SIZE client) FOC_EXCLUDES(mutex_);
  // The layout changed (Render > Layout, or the preview's menu): taken in place at the next picture, as
  // the cast's is (CastComposer::retune), or the picture made again for it where it cannot be.
  void relayout(const layout::LayoutChoice& choice) FOC_EXCLUDES(mutex_);
  // False once the picture cannot be made or shown; problem() says why.
  [[nodiscard]] bool working() const noexcept { return !broken_.load(); }
  [[nodiscard]] std::wstring problem() const FOC_EXCLUDES(mutex_);

  // What the UI thread handed over last, as the picture's thread takes it.
  struct Given {
    Playing playing;
    Clock::time_point read_at;
    SIZE client{};
  };

 private:
  class Work;
  void run();
  void take(Given& out) const FOC_EXCLUDES(mutex_);
  void fail(const std::wstring& why) FOC_EXCLUDES(mutex_);
  [[nodiscard]] std::optional<layout::LayoutChoice> take_relayout() FOC_EXCLUDES(mutex_);

  PictureSetup setup_;
  mutable Mutex mutex_;
  Given given_ FOC_GUARDED_BY(mutex_);
  std::optional<layout::LayoutChoice> relayout_ FOC_GUARDED_BY(mutex_);
  std::wstring problem_ FOC_GUARDED_BY(mutex_);
  std::atomic<bool> quitting_{false};
  std::atomic<bool> broken_{false};
  HANDLE quit_ = nullptr;   // set once: the thread ends
  HANDLE nudge_ = nullptr;  // the window's size changed: the picture is placed again now
  std::thread thread_;      // last: it uses everything above
};

}  // namespace foc::preview
