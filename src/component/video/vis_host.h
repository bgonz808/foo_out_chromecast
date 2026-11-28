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

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace foc {

// A finished picture: 32-bit pixels, blue first, top row first.
struct HostedFrame {
  std::vector<std::uint32_t> pixels;
  int width = 0;
  int height = 0;
  std::uint64_t number = 0;  // counts pictures; 0 means none yet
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
  // `pictures_per_second` is how often its picture is read.
  void start(const GUID& which, int width, int height, int pictures_per_second = kPreviewPicturesPerSecond);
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
  // Sets the copy's clock: the time in the stream it is to believe it is now. The
  // clock runs on from there in real time. Until this is first called, the clock
  // follows the end of the sound given.
  void set_clock(double time);
  // Where in that track the sound just given is, in seconds; it runs on from there.
  void set_position(double track_seconds);

  // Copies the latest picture into `out` if there is one newer than number `after`.
  [[nodiscard]] bool latest(std::uint64_t after, HostedFrame& out) const;

 private:
  class Session;
  std::shared_ptr<Session> session_;
};

// Takes every hosted element down and ends the copies' threads. Called once, when
// foobar2000 is closing.
void shut_down_visualiser_hosts();

}  // namespace foc
