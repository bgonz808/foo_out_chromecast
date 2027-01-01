// A visualiser run as a private second copy, for casting its picture.
//
// An ordinary instance of a visualiser draws what foobar2000 is playing, when
// foobar2000's clock says so. To draw ahead of the music - the buffered sound, at a
// time of our choosing - the visualiser has to be told a different story. So a second
// copy of its component is loaded from a temporary file and we act as its
// foobar2000: every question it asks goes to the real one, except the few that decide
// what it draws - the sound, the time, what is playing - which we answer ourselves.
// The original, in use by the player, is not touched, and neither is the file on disk.
//
// Each copy runs on a thread of its own, which is "the main thread" as far as the
// copy can tell. Its window is real but never shown (cloaked). A copy, once loaded,
// stays loaded until foobar2000 exits.
//
// What this does not do: contain a crash. A hard fault inside the copy is a fault in
// foobar2000.
#pragma once

#include <SDK/foobar2000.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "core/video/gpu/shared_pictures.h"
#include "core/video/host/audio_window.h"

namespace foc {

// A finished picture: 32-bit pixels, blue first, top row first.
struct HostedFrame {
  std::vector<std::uint32_t> pixels;
  int width = 0;
  int height = 0;
  std::uint64_t number = 0;       // counts pictures; 0 means none yet
  std::uint32_t read_micros = 0;  // how long reading it from the window took
  // Of the pictures read so far, how many differed from the one read before: the
  // visualiser's own drawing rate, as opposed to how often it is read.
  std::uint64_t distinct = 0;
  // A picture left on the graphics card (see share_on_card): then `pixels` are not it.
  std::optional<video::SharedPicture> shared;
  // When the visualizer finished it, and the time its clock had last told it then: the
  // stream time it drew (latency and sync, on the Video page); none if it did not ask.
  std::chrono::steady_clock::time_point finished;
  std::optional<double> drawn_at;
};

// The copy's clock as the visualiser saw it, counted since the host started.
struct ClockFigures {
  std::uint64_t reads = 0;            // times the visualiser asked for the time
  std::uint64_t held_back = 0;        // answers held at the last one, because the clock was set back
  std::uint32_t largest_step_us = 0;  // the largest step between two answers in a row
  std::uint64_t jumps = 0;            // times it was set forward by more than a frame
  double last_time = 0.0;             // the last time it was told
  std::uint64_t sound_restarts = 0;   // times its sound began again elsewhere in the stream
  std::uint64_t feeds = 0;            // pieces of sound given to it
  std::uint32_t sessions = 0;         // our elements now living in that copy
  // Its reads of the sound (and spectra) against what is held: a stretch reaching past
  // the newest sound reads silence there - drawn before its sound had come; one reaching
  // before the oldest kept, silence too - forgotten. And how far past the time it was
  // told it reads, at most (what a frame needs to have come before it is drawn).
  std::uint64_t reads_past_end = 0;
  std::uint32_t most_past_end_us = 0;
  std::uint64_t reads_before_start = 0;
  std::uint32_t most_reach_us = 0;
  // Its reads of the sound, and how far before the time it was told they start, at most
  // (what is kept behind the picture for it).
  std::uint64_t sound_reads = 0;
  std::uint32_t most_reach_back_us = 0;
  // The sound kept for it: room had, and sound written over while still wanted.
  video::AudioWindow::Figures window;
};

class VisualiserHost {
 public:
  static constexpr int kPreviewPicturesPerSecond = 30;

  enum class State : std::uint8_t { Idle, Starting, Running, Failed };

  VisualiserHost();
  ~VisualiserHost();
  VisualiserHost(const VisualiserHost&) = delete;
  VisualiserHost& operator=(const VisualiserHost&) = delete;
  VisualiserHost(VisualiserHost&&) = delete;
  VisualiserHost& operator=(VisualiserHost&&) = delete;

  // Starts a private copy of the element `which` (as installed in foobar2000),
  // drawing at this size with the settings last kept for it. Returns at once: state()
  // says how it went. Call from foobar2000's main thread.
  // `pictures_per_second` is how often its picture is read. `cast_rate`: the cast's frames a second,
  // to which a frame-rate limit of its own that is lower is raised in its settings (own_limit.h; 0:
  // left as kept).
  void start(const GUID& which, int width, int height, int pictures_per_second = kPreviewPicturesPerSecond,
             std::uint32_t cast_rate = 0);

  // A frame-rate limit of its own that start() or reload_settings() raised to the cast's rate: what it
  // was. Once each time (then forgotten). From the thread that calls start().
  [[nodiscard]] std::optional<std::uint32_t> take_raised_limit() noexcept {
    return std::exchange(raised_from_, std::nullopt);
  }
  // Takes the element down. The copy of its component stays loaded.
  void stop();

  [[nodiscard]] State state() const;
  // Why it failed, in a sentence; empty otherwise.
  [[nodiscard]] std::string problem() const;

  // Sound for it to draw: samples of all channels in turn, starting at `time` seconds
  // in the stream. The copy's clock follows the end of what it has been given.
  void feed(std::span<const float> interleaved, std::uint32_t sample_rate, std::uint32_t channels,
            double time);
  // What it should believe is playing.
  void set_track(const metadb_handle_ptr& track);
  // Sets the copy's clock: the time in the stream it is to believe it is now, and
  // how fast it runs from there (1 is real time). The visualiser never sees it go
  // backwards: a clock set back holds still until it has caught up. Until this is
  // first called, the clock follows the end of the sound given.
  void set_clock(double time, double speed = 1.0);
  // Frames on demand (instead of set_clock): the copy's clocks stand at `time` - the
  // stream's, and the counters the visualizer times its own motion by - and one picture,
  // drawn there, is asked for: the visualizer draws it as soon as it can and is then held
  // until the next step. A component's copy is one: other elements of it hosted
  // meanwhile (the preview's) are told the same time. Call from the thread that calls
  // start(); end_steps() (or stop()) gives the visualizer its own pace back, its
  // counters running on in real time - the stream's clock is then set_clock's again.
  // Returns the number of the newest picture as it asks: the one drawn for this step is
  // a later one (wait_picture; one finished before the ask was drawn for another time).
  std::uint64_t step(double time);
  void end_steps();
  // How a wait for a picture ended (wait_picture).
  enum class Answer : std::uint8_t {
    Drawn,     // it came
    Declined,  // the visualizer will not draw for that time: a pace of its own (PictureSink::unanswerable)
    None,      // none in time, and not declined
  };
  // Waits for the picture step(`time`) asked for - one newer than number `after`, drawn
  // for that time (a visualizer that never asks the time: any newer one) - at most
  // `at_most`.
  [[nodiscard]] Answer wait_picture(std::uint64_t after, double time,
                                    std::chrono::milliseconds at_most) const;
  [[nodiscard]] ClockFigures clock_figures() const;
  // A new stream: the clock starts again at `time` (it may go back, once).
  void restart_clock(double time);
  // Where in that track the sound just given is, in seconds; it runs on from there with the clock
  // (`runs_on`) since `at`, when it was there - or stays there until told again.
  void set_position(double track_seconds, bool runs_on = true,
                    std::chrono::steady_clock::time_point at = std::chrono::steady_clock::now());

  // Nothing is being cast (no sound for a while): the visualizer is held to a couple of
  // pictures a second and nothing is read from it, until this is called with false.
  // Call from the thread that calls start().
  void set_idle(bool idle);

  // Draws at this size from now - smaller than its place when it falls behind, scaled up
  // into it (core/video/host/draw_scale.h) - as if its window had been resized. Call from
  // the thread that calls start().
  void resize(int width, int height);
  // Its window painted again now: a visualizer that draws in a chain of its own (projectM:
  // each frame asks for the next) may need a reason to draw after a resize. Call from the
  // thread that calls start().
  void nudge();

  // When the next picture is wanted: the visualizer draws one picture for it, finished
  // by then (see set_picture_due). Any thread; cheap (nothing is woken).
  void set_due(std::chrono::steady_clock::time_point due);

  // The element's kept settings changed (the preview's instance of it was changed by
  // the user): they are read again and given to the running element. Call from the
  // thread that calls start().
  void reload_settings();

  // Pictures drawn with Direct3D on this card (video::card_id) are handed over there
  // (zero copy: HostedFrame::shared) instead of in memory; none: all in memory. Call
  // from the thread that calls start().
  void share_on_card(std::optional<std::uint64_t> card);

  // Copies the latest picture into `out` if there is one newer than number `after`.
  [[nodiscard]] bool latest(std::uint64_t after, HostedFrame& out) const;

 private:
  class Session;
  // Its settings, as kept, with a frame-rate limit of its own raised to the cast's rate (own_limit.h).
  [[nodiscard]] std::vector<std::byte> settings_for_cast(const GUID& which);

  std::shared_ptr<Session> session_;
  std::optional<std::uint64_t> shared_card_;
  std::string refused_;  // why the element was not started (it crashed foobar2000 before)
  std::optional<std::uint32_t> raised_from_;  // (take_raised_limit)
  std::uint32_t cast_rate_ = 0;               // (start)
  bool stepping_ = false;                     // step() since the last end_steps()
  bool idle_ = false;
};

// Takes every hosted element down and ends the copies' threads. Called once, when
// foobar2000 is closing.
void shut_down_visualiser_hosts();

}  // namespace foc
