// A live picture of the cast picture, for the Video page: what the pipeline is doing
// and how it has been doing - figures per second, timing histograms, the encoder's
// output, and what the sender did with it. The pipeline publishes into it once a
// second; the output adds its decisions; the page reads a copy when it repaints.
// Nothing here is persisted.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "copy_graphics.h"
#include "core/rolling_counts.h"
#include "core/rolling_series.h"
#include "core/sync.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/stats/stage_timing.h"
#include "core/video/stats/video_stats.h"
#include "core/video/stream/video_frames.h"
#include "video_settings.h"
#include "vis_host.h"

namespace foc {

inline constexpr std::size_t kPictureSeconds = 120;
using PictureHistory = RollingSeries<std::uint32_t, kPictureSeconds>;

struct VideoStatus {
  // "off", "starting", "running", "failed"; with the reason when it failed.
  std::string state = "off";
  std::string problem;
  std::string visualiser;
  std::string encoder;
  bool hardware = false;
  bool gpu = false;      // pictures reach the encoder as textures on its graphics card
  std::string gpu_note;  // how setting that up went
  // The settings the encoder was asked for and what became of each (the Codec page).
  std::vector<video::SettingNote> settings_taken;
  std::uint32_t width = video_settings::kWidth;
  std::uint32_t height = video_settings::kHeight;
  std::uint32_t frames_per_second = video_settings::kFramesPerSecond;
  std::uint32_t kbps = video_settings::kKbps;

  // Each second, for the last two minutes.
  PictureHistory frames;     // encoded
  PictureHistory pictures;   // pictures read from the visualiser and used
  PictureHistory distinct;   // of those, ones that differed from the one before
  PictureHistory repeats;    // frames that repeated the picture before
  PictureHistory behind_ms;  // how far behind the sound's head
  PictureHistory waited_ms;  // the sound's wait for the picture

  // Per frame (or picture), recent: microseconds.
  // Each stage of making a picture, picture by picture (histogram and exact marks).
  video::StageTiming between;       // from one new picture of the visualizer's to the next
  video::StageTiming take;          // taking it, on the visualizer's drawing thread
  video::StageTiming compose_take;  // the layout: taking the picture in (copy or upload)
  video::StageTiming compose_draw;  // the layout: the drawing calls
  video::StageTiming compose_end;   // the layout: Direct2D carrying them out (EndDraw)
  video::StageTiming convert;       // to the encoder's NV12 (graphics card or processor)
  video::StageTiming encode;        // handing it to the encoder
  // Frames on demand: from asking the visualizer for a frame to its picture (or to giving
  // up on it); and whether frames are made that way at all.
  video::StageTiming ask;
  bool on_demand = false;
  // The hand-over's steps: wrapping the picture, waiting to be asked for it, giving it,
  // taking the frames ready (encoders that say when they want pictures).
  video::StageTiming encode_wrap;
  video::StageTiming encode_wait;
  video::StageTiming encode_give;
  video::StageTiming encode_give_kcycles;  // the thread's own work in it, thousands of cycles
  video::StageTiming encode_take;

  // Latency: how old a new picture is (since the visualizer finished it) when the
  // picture thread takes it, when its frame comes out of the encoder, and when that
  // frame is handed to the connection (the current stream's); and sync: the stream time
  // the picture was drawn for against its frame's place in the stream (not while
  // catching up at a stream's start).
  video::LatencyTiming age_taken;
  video::LatencyTiming age_encoded;
  video::LatencyTiming age_sent;
  video::SyncTiming sync;

  // The encoder's output (frame kinds, sizes, quantiser, encode time, bitrate,
  // keyframes) and what the sender did with it.
  video::VideoStats stats{video_settings::kFramesPerSecond, video_settings::kWidth, video_settings::kHeight};
  video::SendFigures sent;
  std::uint64_t dropped = 0;  // frames the queue dropped because nobody took them
  std::size_t queued = 0;

  // Totals since the pipeline started.
  std::uint64_t streams = 0;
  std::uint64_t frames_total = 0;
  std::uint64_t repeats_total = 0;
  std::uint64_t catch_up_total = 0;
  ClockFigures clock;        // the visualiser's clock, as it saw it
  GraphicsFigures graphics;  // its pictures, taken where presented; its window's questions

  // Decisions and failures, oldest first, each with its clock time.
  std::vector<std::string> events;
};

class VideoBoard {
 public:
  [[nodiscard]] static VideoBoard& instance();

  // The pipeline's periodic report: everything except the events, which the board keeps.
  void publish(const VideoStatus& status) FOC_EXCLUDES(mutex_);
  void add_event(std::string text) FOC_EXCLUDES(mutex_);
  // To the events' file only, when there is one (a test aid): for what has a page of its
  // own and would crowd the list here.
  void add_to_file(std::string_view text) FOC_EXCLUDES(mutex_);
  // A test aid: every event also goes to this file, with milliseconds since the
  // process started (empty: none).
  void set_event_file(std::wstring path) FOC_EXCLUDES(mutex_);
  [[nodiscard]] VideoStatus snapshot() const FOC_EXCLUDES(mutex_);

  static constexpr std::size_t kMaxEvents = 16;

 private:
  void write_to_file(std::string_view text) FOC_REQUIRES(mutex_);

  std::wstring event_file_ FOC_GUARDED_BY(mutex_);
  VideoBoard() = default;

  mutable Mutex mutex_;
  VideoStatus current_ FOC_GUARDED_BY(mutex_);
};

}  // namespace foc
