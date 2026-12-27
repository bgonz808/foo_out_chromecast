// A live picture of the cast picture, for the Video page: what the pipeline is doing
// and how it has been doing - figures per second, timing histograms, the encoder's
// output, and what the sender did with it. The pipeline publishes into it once a
// second; the output adds its decisions; the page reads a copy when it repaints.
// Nothing here is persisted.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "copy_graphics.h"
#include "core/rolling_counts.h"
#include "core/rolling_series.h"
#include "core/sync.h"
#include "core/trace.h"
#include "core/video/encode/rate_guard.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/stats/stage_timing.h"
#include "core/video/stats/video_stats.h"
#include "core/video/stats/visualizer_summary.h"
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
  bool hevc = false;     // the codec it encodes (else H.264), after any fall back
  bool ten_bit = false;  // HEVC Main10
  std::string gpu_note;  // how setting that up went
  // The settings the encoder was asked for and what became of each (the Codec page).
  std::vector<video::SettingNote> settings_taken;
  std::uint32_t width = video_settings::kWidth;
  std::uint32_t height = video_settings::kHeight;
  std::uint32_t frames_per_second = video_settings::kFramesPerSecond;
  std::uint32_t kbps = video_settings::kKbps;
  // The visualizer drawn smaller than its place and scaled up (draw_scale.h): eighths of
  // the place each way (8: whole), the size drawn, the share of the pictures wanted it drew
  // at the last change (per mille), why, and when.
  std::uint32_t draw_eighths = 8;
  std::uint32_t drawn_width = 0;
  std::uint32_t drawn_height = 0;
  std::uint32_t draw_drew_permille = 0;
  std::string_view draw_why;
  std::chrono::steady_clock::time_point draw_changed;
  // The visualizer being cast, and its cast so far as the Visualizers page shows it: per
  // frame its drawing, the encoder's time, the whole frame (marks); per second the seconds,
  // late seconds and new pictures (visualizer_summary.h).
  GUID visualiser_id{};
  video::VisualizerSummary summary;

  // Each second, for the last two minutes.
  PictureHistory frames;        // encoded
  PictureHistory pictures;      // pictures read from the visualiser and used
  PictureHistory distinct;      // of those, ones that differed from the one before
  PictureHistory repeats;       // frames that repeated the picture before
  PictureHistory behind_ms;     // how far behind the sound's head
  PictureHistory waited_ms;     // the sound's wait for the picture
  PictureHistory new_pictures;  // frames that changed what the device shows
  PictureHistory still_ms;      // the longest stretch without a new picture, ending in that second

  // Per frame (or picture), recent: microseconds. What is shown of each timing (its
  // digest: stage_timing.h); the timings themselves are the pipeline's.
  // Each stage of making a picture, picture by picture (histogram and exact marks).
  video::StageDigest between;       // from one new picture of the visualizer's to the next
  video::StageDigest take;          // taking it, on the visualizer's drawing thread
  video::StageDigest compose_take;  // the layout: taking the picture in (copy or upload)
  video::StageDigest compose_draw;  // the layout: the drawing calls
  video::StageDigest compose_end;   // the layout: Direct2D carrying them out (EndDraw)
  // Layout C's band as the graphics card took it, step by step (one band in a few is timed:
  // band_clock.h).
  video::StageDigest card_backdrop;
  video::StageDigest card_shadows;
  video::StageDigest card_cases;
  video::StageDigest card_fill;
  video::StageDigest card_text;
  // Its shadows: one pixel to this many of the picture's each way (shadow_scale.h); set (an unlisted
  // test aid), or as the card keeps up - then why it last changed (empty: as started), and when.
  std::uint32_t shadow_scale = 1;
  bool shadow_fixed = false;
  std::string shadow_why;
  std::chrono::steady_clock::time_point shadow_changed;
  // Pictures whose band text was laid from the copy kept of it, not drawn again (since the stream
  // started), of the bands drawn.
  std::uint64_t text_reused = 0;
  // What has the band drawn anew in every picture, not only when it changes (empty: nothing).
  std::string_view band_every_picture;
  video::StageDigest convert;   // to the encoder's NV12 (graphics card or processor)
  video::StageDigest readback;  // the NV12 picture from the card for the software encoder (step 3)
  video::StageDigest encode;    // handing it to the encoder
  // Frames on demand: from asking the visualizer for a frame to its picture (or to giving
  // up on it); and whether frames are made that way at all.
  video::StageDigest ask;
  bool on_demand = false;
  // The hand-over's steps: wrapping the picture, waiting to be asked for it, giving it,
  // taking the frames ready (encoders that say when they want pictures).
  video::StageDigest encode_wrap;
  video::StageDigest encode_wait;
  video::StageDigest encode_give;
  video::StageDigest encode_give_kcycles;  // the thread's own work in it, thousands of cycles
  video::StageDigest encode_take;

  // Latency: how old a new picture is (since the visualizer finished it) when the
  // picture thread takes it, when its frame comes out of the encoder, and when that
  // frame is handed to the connection (the current stream's); and sync: the stream time
  // the picture was drawn for against its frame's place in the stream (not while
  // catching up at a stream's start).
  video::LatencyDigest age_taken;
  video::LatencyDigest age_encoded;
  video::LatencyDigest age_sent;
  video::SyncDigest sync;

  // The encoder's output (frame kinds, sizes, quantiser, encode time, bitrate,
  // keyframes) and what the sender did with it.
  video::VideoStats stats{video_settings::kFramesPerSecond, video_settings::kWidth, video_settings::kHeight};
  video::SendFigures sent;
  // What the rate guard did (quality mode): rate_guard.h.
  video::WeightFigures weight;
  std::uint64_t dropped = 0;  // frames the queue dropped because nobody took them
  std::size_t queued = 0;

  // Totals since the pipeline started.
  std::uint64_t streams = 0;
  std::uint64_t frames_total = 0;
  std::uint64_t repeats_total = 0;
  std::uint64_t catch_up_total = 0;
  // Frames held - the picture before stays, nothing drawn or encoded - by why, in all.
  struct Held {
    std::uint64_t unchanged = 0;  // nothing new to show
    std::uint64_t busy = 0;       // behind the sound, the encoder busy: held to keep time
    std::uint64_t late = 0;       // too late for the device: given up
    std::uint64_t heavy = 0;      // the stream too heavy: every other picture held
    std::uint64_t passed = 0;     // the picture's clock passed them (live)
    std::uint64_t paced = 0;      // between the frames that get a new picture, 1 in `stride`
  };
  Held held;
  std::uint32_t stride = 1;        // 1 frame in this many gets a new picture now (the encoder not keeping up)
  std::uint32_t encoder_pace = 0;  // pictures a second the encoder takes while they wait (0: keeps up)
  // How far ahead of what the device needs next the picture is made (ms; negative: behind
  // it); trace::kNotPlaying while the device does not play.
  std::int32_t ahead_ms = trace::kNotPlaying;
  // What would carry more pictures here, said when the encoder could not keep up for long.
  std::string suggestion;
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
  // The same into one kept by the caller (a page, painted once a second): its words and
  // lists are assigned over, their room reused - a fresh copy was an allocation for each.
  void snapshot(VideoStatus& into) const FOC_EXCLUDES(mutex_);

  // Whether somebody is looking: a page asked for a snapshot, or for the version, in
  // the last few seconds. The pipeline's report every second is worth making only then
  // (a digest of every timing, and a copy of it all); its reports at a change of state
  // - started, failed, stopped - are made whatever, so that the last picture's figures
  // are there for a page opened afterwards.
  [[nodiscard]] bool watched() const noexcept;
  // A count that changes whenever what a snapshot would hold does. Asking is looking
  // (see watched()): a page that paints only on a change asks this every second.
  [[nodiscard]] std::uint64_t version() const noexcept;

  // The cast visualizer's figures between the once-a-second reports: published several times
  // a second, and only while a page reads them (live_wanted) - a row that follows them is
  // painted alone, without the whole status copied each time.
  void publish_live(const video::VisualizerSummary& summary) FOC_EXCLUDES(mutex_);
  void live(video::VisualizerSummary& into) const FOC_EXCLUDES(mutex_);
  // Changes with each publish_live (0: none yet). Asking is reading (live_wanted).
  [[nodiscard]] std::uint64_t live_version() const noexcept;
  [[nodiscard]] bool live_wanted() const noexcept;

  static constexpr std::size_t kMaxEvents = 16;

 private:
  void write_to_file(std::string_view text) FOC_REQUIRES(mutex_);

  std::wstring event_file_ FOC_GUARDED_BY(mutex_);
  VideoBoard() = default;

  void looked() const noexcept;

  mutable Mutex mutex_;
  VideoStatus current_ FOC_GUARDED_BY(mutex_);
  std::atomic<std::uint64_t> version_{1};
  mutable std::atomic<std::uint64_t> looked_at_ms_{0};  // GetTickCount64 of the last look; 0: never
  video::VisualizerSummary live_ FOC_GUARDED_BY(mutex_);
  std::atomic<std::uint64_t> live_version_{0};
  mutable std::atomic<std::uint64_t> live_read_ms_{0};  // GetTickCount64 of the last read of the live figures
};

}  // namespace foc
