#include "video_pipeline.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <SDK/abort_callback_impl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "component/cover_art.h"
#include "component/status.h"
#include "component/video/compose/cast_composer.h"
#include "component/video/compose/cast_tap.h"
#include "component/video/compose/layout_painter.h"
#include "component/video/layout/band_clock.h"
#include "component/video/layout/cover_worker.h"
#include "component/video/layout/layout_choice.h"
#include "component/video/layout/layout_feed.h"
#include "component/video/layout/layout_scope.h"
#include "component/video/osd/stats_osd.h"
#include "component/video/visualizers/waveform_bar.h"
#include "copy_graphics.h"
#include "core/attributes.h"
#include "core/diagnostics/holdings.h"
#include "core/diagnostics/moved_bytes.h"
#include "core/diagnostics/own_heap.h"
#include "core/diagnostics/resource_ledger.h"
#include "core/log.h"
#include "core/memory/buffer_pool.h"
#include "core/memory/byte_ring.h"
#include "core/sync.h"
#include "core/thread_name.h"
#include "core/timing/delays.h"
#include "core/timing/life_stages.h"
#include "core/timing/start_rules.h"
#include "core/timing/start_timeline.h"
#include "core/trace.h"
#include "core/video/encode/encoder_feed.h"
#include "core/video/encode/frame_kind.h"
#include "core/video/encode/keyframe_policy.h"
#include "core/video/encode/level_limits.h"
#include "core/video/encode/nv12.h"
#include "core/video/encode/rate_guard.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/gpu/card_work.h"
#include "core/video/gpu/gpu_nv12.h"
#include "core/video/gpu/reference_copy.h"
#include "core/video/gpu/shared_pictures.h"
#include "core/video/host/answer_watch.h"
#include "core/video/host/draw_rate.h"
#include "core/video/host/draw_scale.h"
#include "core/video/package/fmp4.h"
#include "core/video/route/inventory.h"
#include "core/video/route/route_plan.h"
#include "core/video/stream/frame_timing.h"
#include "core/video/stream/frames_in_flight.h"
#include "core/video/stream/link_steps.h"
#include "core/video/stream/picture_clock.h"
#include "core/video/stream/picture_pace.h"
#include "core/video/stream/stride_steps.h"
#include "core/video/stream/video_frames.h"
#include "picture_keeper.h"
#include "video_board.h"
#include "video_settings.h"
#include "vis_host.h"
#include "visualizers/visualizer_choices.h"

namespace foc {
namespace {

// How long the thread sleeps when it has nothing to do: short enough that a frame
// is never late by much, long enough to cost nothing.
constexpr std::chrono::milliseconds kIdleWait{4};
// While idle the thread wakes when something arrives, and at least this often (the
// figures are published once a second).
constexpr std::chrono::milliseconds kIdleTick{1000};
// The waits are in core/timing/delays.h, asked where each is decided: no sound for
// Delay::VisualizerQuiet, the visualizer idles; no stream for Delay::PictureRest (its
// output open) or Delay::PictureAfterOutput (its output closed), the pipeline rests - its
// encoder, layout and hosted visualizer are let go, and its thread ends.
// Frames a stream's queue keeps when nobody is taking them.
constexpr std::size_t kQueuedSeconds = 8;
constexpr std::size_t kBytesPerKilobit = 125;
constexpr double kMicrosEachMilli = 1000.0;
// Figures are published this often; the histograms start a new generation every
// few minutes, so that they show what it has been like lately.
constexpr std::chrono::seconds kPublishEvery{1};
// A picture that did not change is not encoded again - the frame before it stays on
// screen - except this often, so that every fragment of the stream carries one.
constexpr std::uint64_t kRefreshFrames = 30;
constexpr std::uint64_t kRotateEverySeconds = 300;
// A new cover's keyframe not this soon after another (a stream's first cover comes ~0.2 s
// after its first keyframe: a second one there cost ~100 KB at 2160p).
constexpr std::uint32_t kCoverKeyNotWithinSeconds = 2;
using Clock = std::chrono::steady_clock;

std::uint32_t micros_since(Clock::time_point start) noexcept {
  return static_cast<std::uint32_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
}

std::chrono::microseconds time_since(Clock::time_point start) noexcept {
  return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start);
}

using layout::CoverDrop;
using layout::CoverWorker;
using life_stages::Part;
using life_stages::Way;

// The frame ring's blocks as they change, to the trace (FrameRing): the page faults a
// block made brings - its pages touched once as frames fill it - get a name there (the
// user, 2026-12-06: blips of ~500 a second after "Memory" fell 34 MB). Nothing when no
// session listens.
void trace_frame_ring(const ByteRing::Change& change) noexcept {
  using What = ByteRing::Change::What;
  std::string_view what = "made";
  switch (change.what) {
    case What::None:
      return;
    case What::Made:
      break;
    case What::Grown:
      what = "grown";
      break;
    case What::Shrunk:
      what = "shrunk";
      break;
    case What::Idled:
      what = "idled";
      break;
    case What::LetGo:
      what = "let go";
      break;
  }
  trace::frame_ring(what, change.before, change.after, change.in_flight, change.peak, change.expected);
}

// The parts' last times one way, as a line for the events ("encoder 301 ms, ..."):
// those this thread times itself (the host's window and the shared textures are the
// visualizer's thread's, and may not have been let go of yet).
std::string stages_line(Way way) {
  constexpr std::array<Part, 8> kHere{Part::Encoder, Part::EncoderThread, Part::Converter,  Part::Composer,
                                      Part::Host,    Part::FirstPicture,  Part::FirstFrame, Part::All};
  const life_stages::Snapshot now = life_stages::snapshot();
  std::string line;
  for (const Part part : kHere) {
    const life_stages::Figures& figures =
        now.parts.at(static_cast<std::size_t>(part)).at(static_cast<std::size_t>(way));
    if (figures.count == 0) {
      continue;
    }
    constexpr double kMicrosPerMilli = 1000.0;
    line += std::format("{}{} {:.1f} ms", line.empty() ? "" : ", ", life_stages::name(part),
                        figures.last_us / kMicrosPerMilli);
  }
  return line;
}

// The bits a codec is encoded at: 10 are HEVC's alone (Main10); H.264 stays at 8.
constexpr video::Depth depth_for(video::Codec codec, video::Depth asked) noexcept {
  return codec == video::Codec::Hevc ? asked : video::Depth::Eight;
}

// A piece of what the output handed over, in order: sound for one stream, or the
// start or end of a stream.
struct Piece {
  std::uint64_t stream = 0;  // 0: no stream is being written any more
  std::shared_ptr<video::VideoFrames> frames;
  std::uint32_t sample_rate = 0;
  std::uint32_t channels = 0;
  std::vector<float> samples;
  double start_seconds = 0.0;  // where in its track the stream starts
};

// A track that begins at a point of a stream's sound. The output names the track just
// before it writes the track's first samples, so the sound written so far is where it
// begins: with tracks joined into one stream (gapless), inside the stream.
struct TrackMark {
  std::uint64_t stream = 0;  // the stream being written then; 0: none (it applies at once)
  std::uint64_t at = 0;      // sample frames into that stream
  metadb_handle_ptr track;
};

}  // namespace

class VideoPipeline::Worker {
 public:
  explicit Worker(const Setup& setup)
      : setup_(setup),
        draw_scale_(video::draw_scale_settings(setup.draw_adapt != DrawAdapt::Reluctant)),
        thread_([this] { run(); }) {
    frame_ring_->expect(in_flight_for(kbps_set()));  // (measured from the first second on)
  }
  ~Worker() {
    {
      const MutexLock lock(mutex_);
      stopping_ = true;
    }
    arrived_.notify_all();
    if (thread_.joinable()) {
      thread_.join();
    }
  }
  Worker(const Worker&) = delete;
  Worker& operator=(const Worker&) = delete;
  Worker(Worker&&) = delete;
  Worker& operator=(Worker&&) = delete;

  // Null if the pipeline is resting (see rest_at): a fresh one takes the stream.
  [[nodiscard]] std::shared_ptr<video::VideoFrames> begin_stream(std::uint32_t sample_rate,
                                                                 std::uint32_t channels, double start_seconds)
      FOC_EXCLUDES(mutex_) {
    std::shared_ptr<video::VideoFrames> frames;
    {
      const MutexLock lock(mutex_);
      if (resting_.load()) {
        return nullptr;
      }
      frames = std::make_shared<video::VideoFrames>(
          setup_.width, setup_.height, setup_.frames_per_second,
          static_cast<std::size_t>(timing().frames_in(kQueuedSeconds)), codec_.load());
      frames->seed_parameters(parameters_);
      frames->expect_bytes_per_second(std::size_t{kbps_set()} *
                                      kBytesPerKilobit);  // (measured, once a second)
      written_ = 0;
      writing_ = Piece{.stream = ++streams_,
                       .frames = frames,
                       .sample_rate = sample_rate,
                       .channels = channels,
                       .samples = {},
                       .start_seconds = start_seconds};
      incoming_.push_back(writing_);
    }
    arrived_.notify_all();
    return frames;
  }

  void sound(std::span<const audio_sample> interleaved) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    if (writing_.stream == 0) {
      return;
    }
    // Into pieces of half a second of the stream's sound each, from the pool. A piece is
    // never grown: a chunk it has no room for starts the next. (Grown, a piece was made
    // anew again and again while the pipeline's thread was busy - after a skip 2.5 MB at a
    // time, 50 times a minute, measured 2026-12-04 - and given back too large to keep.)
    const std::size_t room =
        std::max(interleaved.size(), (std::size_t{writing_.sample_rate} * writing_.channels) / 2);
    if (incoming_.empty() || incoming_.back().stream != writing_.stream ||
        incoming_.back().samples.capacity() - incoming_.back().samples.size() < interleaved.size()) {
      incoming_.push_back(writing_);
      incoming_.back().samples = sound_buffers_.take(room);
    }
    std::vector<float>& samples = incoming_.back().samples;
    const std::size_t at = samples.size();
    samples.resize(at + interleaved.size());  // (within its room: nothing made)
    std::ranges::transform(interleaved, samples.begin() + static_cast<std::ptrdiff_t>(at),
                           [](audio_sample sample) { return static_cast<float>(sample); });
    moved::add(moved::Stage::SoundIn, interleaved.size() * sizeof(float));
    written_ += interleaved.size() / std::max<std::size_t>(writing_.channels, 1);
    arrived_.notify_all();  // an idle thread sleeps until something arrives
  }

  void end_streams() FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      writing_ = Piece{};
      written_ = 0;
      incoming_.clear();  // what was on its way is not wanted any more
      incoming_.push_back(Piece{});
    }
    arrived_.notify_all();
  }

  void set_track(const metadb_handle_ptr& track) FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      marks_in_.push_back(TrackMark{.stream = writing_.stream, .at = written_, .track = track});
    }
    arrived_.notify_all();
  }

  // The lead the device's buffer is to have (the output's target): no frame is made
  // further ahead than that.
  void set_lead(std::uint32_t lead_ms) noexcept { lead_ms_.store(lead_ms); }
  // VideoPipeline::bridge, for bridge_stride on the worker's thread.
  void bridge(std::uint32_t cover_ms, std::uint32_t within_ms) noexcept {
    bridge_ask_.store(kBridgeAsked | (std::uint64_t{cover_ms} << kBridgeCoverShift) | within_ms);
  }
  // A capped quality's bitrate and quality (VideoPipeline::retune), for take_rate on the
  // worker's thread.
  void rate(std::uint32_t kbps, std::uint32_t quality) noexcept {
    rate_ask_.store(kRetuneAsked | (std::uint64_t{kbps} << kRateKbpsShift) | quality);
  }
  // A new size limit (0: whole), FPS target (0: the cast's) and way of adapting, for
  // take_retune on the worker's thread.
  void retune(std::uint32_t budget_kpx, std::uint8_t fps, DrawAdapt adapt) noexcept {
    retune_.store(kRetuneAsked | budget_kpx | (std::uint64_t{fps} << kRetuneFpsShift) |
                  (std::uint64_t{static_cast<std::uint8_t>(adapt)} << kRetuneAdaptShift));
  }

  // Another visualizer (VideoPipeline::switch_visualiser): its drawing settings as a retune, and
  // itself for take_switch on the worker's thread, woken for it.
  void switch_to(const GUID& visualiser, std::uint32_t budget_kpx, std::uint8_t fps, DrawAdapt adapt)
      FOC_EXCLUDES(mutex_) {
    retune(budget_kpx, fps, adapt);
    {
      const MutexLock lock(mutex_);
      switch_to_ = visualiser;
      switch_asked_ = true;
    }
    arrived_.notify_all();
  }

  // Another layout (VideoPipeline::recompose), for take_recompose on the worker's thread, woken
  // for it.
  void recompose_to(const layout::LayoutChoice& choice) FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      recompose_to_ = choice;
      recompose_asked_ = true;
    }
    arrived_.notify_all();
  }

  [[nodiscard]] bool failed() const noexcept { return failed_.load(); }
  [[nodiscard]] bool resting() const noexcept { return resting_.load(); }

  // Its output closed (it is the keeper's now), or an output took it again.
  void orphan(bool orphaned) noexcept FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      if (orphaned) {
        orphaned_ = Clock::now();
      } else {
        orphaned_.reset();
      }
    }
    arrived_.notify_all();  // it reckons again when it is to be let go
  }
  void nudge() noexcept { arrived_.notify_all(); }
  [[nodiscard]] std::string problem() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return problem_;
  }

 private:
  void fail(const std::string& why) FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      problem_ = why;
    }
    failed_.store(true);
    log(LogLevel::Info, "picture: {}", why);
    trace::picture_failed(why);
    status_.state = "failed";
    status_.problem = why;
    VideoBoard::instance().add_event("Picture failed: " + why);
    report();
    if (active_.frames != nullptr) {
      active_.frames->end();  // whoever sends the stream stops waiting for frames
    }
  }

  void run() {
    name_this_thread(L"foo_out_chromecast: picture");
    // Below the player's own threads: making the picture never takes a processor from
    // its user interface (the sound does not pass through here).
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    holdings::set(holdings::Part::Picture, holdings::State::SettingUp, "a stream wants a picture");
    try {
      work();
    } catch (const std::exception& error) {
      fail(std::string("The picture stopped: ") + error.what());
    }
    holdings::set(holdings::Part::Picture, holdings::State::LettingGo,
                  resting_.load() ? "its wait is over" : "its owner let it go");
    holdings::set(holdings::Part::Visualizer, holdings::State::LettingGo);
    {
      const life_stages::Timed timed(Part::Host, Way::LetGo);
      host_.stop();
      stop_wave();
    }
    layout_feed_.reset();  // (its band worker's thread ends)
    if (composer_ != nullptr) {
      const life_stages::Timed timed(Part::Composer, Way::LetGo);
      composer_.reset();
    }
    CastTap::instance().cast_ended();
    tap_ring_.reset();  // (the preview's device it was made on with it)
    tap_reader_.Reset();
    if (on_card_ != nullptr) {
      const life_stages::Timed timed(Part::Converter, Way::LetGo);
      on_card_.reset();
    }
    ring_maker_.reset();
    readback_.reset();
    reference_.reset();    // (its copy's texture is the card's)
    work_device_.Reset();  // (after all made on it)
    card_picture_ = nullptr;
    // Nothing of the last picture outlives the thread (a resting pipeline is not started
    // again: its ring's handles and the pictures in memory would stay until it goes).
    picture_ = HostedFrame{};
    std::vector<std::byte>().swap(nv12_);
    if (ending_) {
      life_stages::took(Part::All, Way::LetGo, time_since(*ending_));
      VideoBoard::instance().add_event("Picture let go: " + stages_line(Way::LetGo));
      VideoBoard::instance().add_event(
          std::format("Locks, waited for since the start: {}", lock_waits_text()));
    }
    holdings::set(holdings::Part::Visualizer, holdings::State::None);
    holdings::set(holdings::Part::Picture, holdings::State::None);
    if (resting_.load()) {
      VideoBoard::instance().add_event(
          "Picture: resting (its wait with no stream is over); it starts again with the next stream");
    }
    if (!failed_.load()) {
      status_.state = "stopped";
      report();
    }
    write_timings_file();
    if (rested_orphaned_) {
      // Kept past its output and now over: what is left of it (this object) is dropped.
      fb2k::inMainThread([] { PictureKeeper::instance().sweep(); });
    }
  }

  // A frame's size to the guard, and what it does about it said - once each time it takes
  // the quantiser over and each time it calls for help - and counted for the Video page.
  void watch_guard(video::RateGuard& guard, const video::EncodedFrame& frame) {
    const video::RateGuard::Figures before = guard.figures();
    guard.came_out(frame.bytes.size(), frame.quantiser, frame.key);
    const video::RateGuard::Figures& now = guard.figures();
    if (now.episodes != before.episodes) {
      VideoBoard::instance().add_event(std::format(
          "Picture too heavy: over {} kbit/s - the quantisers are ours now (from {}): predicted frames "
          "{}, keyframes {}",
          ceiling(), frame.quantiser != 0 ? frame.quantiser : video::RateGuard::kFallbackBase,
          guard.next_quantiser(false), guard.next_quantiser(true)));
    }
    if (now.help_episodes != before.help_episodes) {
      const std::string told = std::format(
          "still over {} kbit/s at the coarsest quantiser: every other picture held until it is under again. "
          "The picture is too heavy for this stream: a lower size, rate or quality would carry it.",
          ceiling());
      log(LogLevel::Warning, "picture: {}", told);
      VideoBoard::instance().add_event("Picture needs help: " + told);
    }
    status_.weight = video::WeightFigures{.frames_raised = now.frames_raised,
                                          .highest = now.highest,
                                          .held = now.held,
                                          .episodes = now.episodes,
                                          .help_episodes = now.help_episodes,
                                          .quantiser = guard.next_quantiser(false),
                                          .key_quantiser = guard.next_quantiser(true),
                                          .helping = guard.helping()};
  }

  // The quantiser for the picture given now: the guard's, if it steers (else the
  // encoder's own: 0).
  [[nodiscard]] std::uint32_t quantiser(bool key) const noexcept {
    return guard_.has_value() ? guard_->next_quantiser(key) : 0;
  }

  // Whether a new picture is still to be encoded: not when the guard calls for help and
  // this is one of the pictures it holds (every other one) - then it is as a picture that
  // did not change: the frame before stays a frame longer, nothing is converted or
  // encoded. (The layout's change, if it was one, is kept for the next picture.)
  [[nodiscard]] bool kept_for_weight(bool changed) {
    if (!changed || keys_.wanted() || !guard_.has_value() || !guard_->hold_for_weight()) {
      return changed;
    }
    layout_changed_ = true;
    return false;
  }

  void make_guard() {
    // In quality mode the encoder spends what a picture asks: kept under the ceiling by
    // our own hand (rate_guard.h) - and, for a target bitrate, at it. The other modes
    // keep to their bitrate themselves.
    guard_.reset();
    if (setup_.rate_control == video::RateControl::Quality || capped()) {
      guard_.emplace(ceiling(), setup_.frames_per_second,
                     std::max<std::uint32_t>(setup_.keyframe_seconds, 1));
      follow_set();
    }
  }

  // A capped quality: the guard keeps to the quality and the bitrate as set.
  void follow_set() noexcept {
    if (capped() && guard_.has_value()) {
      guard_->follow(setup_.kbps, video::RateGuard::quantiser_of(setup_.quality));
    }
  }

  // Whether a quality is kept under the bitrate by our own hand (the Codec page's Quality VBR).
  [[nodiscard]] bool capped() const noexcept {
    return setup_.rate_control == video::RateControl::CappedQuality;
  }

  // The most kbit/s this picture's stream may carry: as set, or its level's ceiling.
  [[nodiscard]] std::uint32_t ceiling() const noexcept {
    return setup_.ceiling_kbps != 0
               ? setup_.ceiling_kbps
               : video::ceiling_kbps(codec_.load() == video::Codec::Hevc, setup_.width, setup_.height,
                                     setup_.frames_per_second, setup_.level);
  }

  // Whether the encoder keeps to the stream's ceiling (core/video/encode/level_limits.h;
  // it is given one in every rate mode, and in "quality" mode an encoder may take the
  // setting and not keep to it). Three seconds running a quarter over it: said, once a
  // pipeline, where the user looks - a stream that heavy does not play (2026-12-02: 85
  // Mbit/s made, the device at half speed and buffering every second and a half).
  void watch_ceiling() {
    if (guard_.has_value()) {
      return;  // (quality mode: the guard keeps it, and says what it does)
    }
    constexpr std::uint64_t kPercent = 100;
    constexpr std::uint64_t kOverPercent = 125;
    constexpr std::uint8_t kSecondsOver = 3;
    const std::uint32_t most = ceiling();
    const std::uint32_t made = status_.stats.kbps_seconds_ago(0);
    const bool over = std::uint64_t{made} * kPercent > std::uint64_t{most} * kOverPercent;
    over_ceiling_ = over ? static_cast<std::uint8_t>(std::min<int>(over_ceiling_ + 1, kSecondsOver)) : 0;
    if (over_ceiling_ < kSecondsOver || over_ceiling_told_) {
      return;
    }
    over_ceiling_told_ = true;
    const std::string told = std::format(
        "{} kbit/s made, over the {} a device is to be sent at this size and rate: the encoder does "
        "not keep to a ceiling in this rate mode. Choose Constant or Variable, or a lower quality.",
        made, most);
    log(LogLevel::Warning, "picture: {}", told);
    VideoBoard::instance().add_event("Picture too heavy: " + told);
  }

  // Layout C's band as the card took it (when this picture's was timed), its shadows' scale and why.
  void note_band_card(const CastComposer::BandCard& card) {
    using Step = layout::BandClock::Step;
    if (card.sample) {
      const auto at = [&card](Step step) { return card.sample->micros.at(static_cast<std::size_t>(step)); };
      ++card_second_.bands;
      for (std::size_t step = 0; step < card_second_.sums.size(); ++step) {
        card_second_.sums.at(step) += card.sample->micros.at(step);
      }
      timings_.card_backdrop.record(at(Step::Backdrop));
      timings_.card_shadows.record(at(Step::Shadows));
      timings_.card_cases.record(at(Step::Cases));
      timings_.card_fill.record(at(Step::Fill));
      timings_.card_text.record(at(Step::Text));
    }
    status_.text_reused += card.text_reused;
    status_.band_every_picture = card.every_picture;
    status_.shadow_scale = card.shadows.scale;
    status_.shadow_fixed = card.shadows.fixed;
    if (const auto& change = card.shadows.change; change && card.shadows.changed != status_.shadow_changed) {
      using Why = video::layout::ShadowScale::Why;
      constexpr double kMillis = 1000.0;
      status_.shadow_changed = card.shadows.changed;
      const char* why = "back over at";
      switch (change->why) {
        case Why::Over:
          why = "band over its share at";
          break;
        case Why::Room:
          why = "room at";
          break;
        case Why::BackDown:
          break;
      }
      status_.shadow_why =
          std::format("{} {:.1f} ms (shadows {:.1f})", why, static_cast<double>(change->band_us) / kMillis,
                      static_cast<double>(change->shadows_us) / kMillis);
    }
  }

  // The record as the pages are to see it, handed to their board: with what is shown of
  // every timing (its digest) as of now. At every change of state, and every second
  // while a page looks.
  void report() {
    status_.between = timings_.between.digest();
    status_.take = timings_.take.digest();
    status_.compose_take = timings_.compose_take.digest();
    status_.compose_draw = timings_.compose_draw.digest();
    status_.compose_end = timings_.compose_end.digest();
    status_.card_backdrop = timings_.card_backdrop.digest();
    status_.card_shadows = timings_.card_shadows.digest();
    status_.card_cases = timings_.card_cases.digest();
    status_.card_fill = timings_.card_fill.digest();
    status_.card_text = timings_.card_text.digest();
    status_.convert = timings_.convert.digest();
    status_.readback = timings_.readback.digest();
    status_.encode = timings_.encode.digest();
    status_.ask = timings_.ask.digest();
    status_.encode_wrap = timings_.encode_wrap.digest();
    status_.encode_wait = timings_.encode_wait.digest();
    status_.encode_give = timings_.encode_give.digest();
    status_.encode_give_kcycles = timings_.encode_give_kcycles.digest();
    status_.encode_take = timings_.encode_take.digest();
    status_.age_taken = timings_.age_taken.digest();
    status_.age_encoded = timings_.age_encoded.digest();
    status_.sync = timings_.sync.digest();
    status_.summary = summary_now();
    if (active_.frames != nullptr) {
      status_.age_sent = active_.frames->sent_ages().digest();
    }
    VideoBoard::instance().publish(status_);
  }

  // A test aid (with the seconds file): every timing's exact marks, in microseconds, to
  // %TEMP%\foo_out_chromecast-timings.csv as the pipeline stops.
  void write_timings_file() const {
    if (!setup_.write_seconds) {
      return;
    }
    std::wstring folder(MAX_PATH + 1, L'\0');
    folder.resize(GetTempPathW(static_cast<DWORD>(folder.size()), folder.data()));
    std::ofstream file(std::filesystem::path(folder) / L"foo_out_chromecast-timings.csv");
    file << "timing,count,min,median,p90,p99,max\n";
    const auto row = [&file](std::string_view name, const auto& timing, std::int64_t zero) {
      constexpr std::array<double, 5> kFractions{0.0, 0.5, 0.9, 0.99, 1.0};
      file << name << ',' << timing.kept();
      if (timing.kept() == 0) {
        file << ",,,,,\n";  // nothing recorded: no marks
        return;
      }
      for (const double fraction : kFractions) {
        file << ',' << (static_cast<std::int64_t>(timing.percentile(fraction)) - zero);
      }
      file << '\n';
    };
    // A list, not a line each: the static analyzer follows every way through a row of calls
    // together (these took it a minute).
    struct Stage {
      std::string_view name;
      const video::StageDigest* timing;
    };
    const std::array<Stage, 18> stages{{
        {.name = "between", .timing = &status_.between},
        {.name = "take", .timing = &status_.take},
        {.name = "compose_take", .timing = &status_.compose_take},
        {.name = "compose_draw", .timing = &status_.compose_draw},
        {.name = "compose_end", .timing = &status_.compose_end},
        {.name = "card_backdrop", .timing = &status_.card_backdrop},
        {.name = "card_shadows", .timing = &status_.card_shadows},
        {.name = "card_cases", .timing = &status_.card_cases},
        {.name = "card_fill", .timing = &status_.card_fill},
        {.name = "card_text", .timing = &status_.card_text},
        {.name = "convert", .timing = &status_.convert},
        {.name = "readback", .timing = &status_.readback},
        {.name = "encode", .timing = &status_.encode},
        {.name = "encode_wrap", .timing = &status_.encode_wrap},
        {.name = "encode_wait", .timing = &status_.encode_wait},
        {.name = "encode_give", .timing = &status_.encode_give},
        {.name = "encode_give_kcycles", .timing = &status_.encode_give_kcycles},
        {.name = "encode_take", .timing = &status_.encode_take},
    }};
    for (const Stage& stage : stages) {
      row(stage.name, *stage.timing, 0);
    }
    row("age_taken", status_.age_taken, 0);
    row("age_encoded", status_.age_encoded, 0);
    row("age_sent", status_.age_sent, 0);
    row("sync", status_.sync, video::SyncScale::kZero);
  }

  // Test aids: each second's figures to %TEMP%\\foo_out_chromecast-seconds.csv, and with them each
  // picture's to foo_out_chromecast-frames.csv - "g" a picture given (frame, microseconds, key), "h"
  // its hand-over on the card (waited, given, taken, microseconds), "f" a frame out (frame, key, bytes,
  // quantiser); every Nth picture given, as given, to foo_out_chromecast-input.yuv (reference_every).
  void open_seconds_file() {
    std::wstring folder(MAX_PATH + 1, L'\0');
    folder.resize(GetTempPathW(static_cast<DWORD>(folder.size()), folder.data()));
    if (setup_.reference_every > 0) {
      reference_ = std::make_unique<video::ReferenceCopy>(
          std::filesystem::path(folder) / L"foo_out_chromecast-input.yuv",
          std::filesystem::path(folder) / L"foo_out_chromecast-input.csv", setup_.reference_every);
    }
    if (!setup_.write_seconds) {
      return;
    }
    frames_file_ =
        std::make_unique<std::ofstream>(std::filesystem::path(folder) / L"foo_out_chromecast-frames.csv");
    seconds_file_ =
        std::make_unique<std::ofstream>(std::filesystem::path(folder) / L"foo_out_chromecast-seconds.csv");
    *seconds_file_
        << "second,frames,pictures,new,held,catchup,behind_ms,fed,longest_encode_us,speed,made,due,"
           "queued,written,left_out,vis_time,vis_reads,held_back,jumps,feeds,gpu,on_card,read_us,"
           "convert_us,share_refused,acquire_us,paint_us,end_draw_us,vp_us,presents,past_end,past_end_ms,"
           "before_start,reach_ms,reach_back_ms,given_up_late,given_up_gone,made_late,sound_pages,sound_lost,"
           "played,kept_time,without_video,held_unchanged,held_late,held_heavy,held_passed,new_pictures,"
           "still_ms,held_paced,stride,ahead_ms,encoder_pace,draw_us,encoder_us,text_reused,shadow_scale,"
           "card_bands,card_backdrop_us,card_shadows_us,card_cases_us,card_fill_us,card_text_us,link_stride,"
           "link_kbps,stream_kbps,link_share\n";
  }

  // What there is to route the picture over (core/video/route): the cards and their
  // encoders, and where this encoder is. Said in the events.
  void take_route_inventory(const video::VideoEncoder& encoder) {
    const Clock::time_point taking = Clock::now();
    const video::route::Taken taken = video::route::take_inventory(codec_.load(), setup_.width, setup_.height,
                                                                   setup_.frames_per_second, setup_.layout);
    inventory_ = taken.inventory;
    if (!hardware_allowed_) {
      for (video::route::Card& card : inventory_.cards) {
        card.encodes = false;  // (the test switch: as on a PC with no hardware encoder)
      }
    }
    if (!encoder.hardware()) {
      encode_place_ = video::route::kProcessor;
    } else if (const std::optional<std::uint64_t> card = encoder.card(); card) {
      encode_place_ = video::route::card_index(inventory_, *card);
    } else {
      // A hardware encoder given pictures in memory does not say its card: the first that
      // has an encoder (the order it was chosen in).
      const std::optional<video::route::Route> rules = video::route::today(inventory_);
      encode_place_ = rules ? rules->encode : video::route::kProcessor;
    }
    std::string cards;
    for (std::uint8_t index = 0; index < inventory_.card_count; ++index) {
      const video::route::Card& card = inventory_.cards.at(index);
      cards += std::format("{}{:04X} ({})", cards.empty() ? "" : ", ", card.vendor,
                           card.encodes ? "encoder" : "no encoder");
    }
    VideoBoard::instance().add_event(
        std::format("Route: cards {}; software encoder {}; listed in {} us (the encoders {})",
                    cards.empty() ? "none" : cards, inventory_.software_encoder ? "yes" : "no",
                    micros_since(taking), taken.encoders_listed ? "listed" : "as remembered"));
  }

  // At the first picture, where it is drawn is known: the route taken, against the rules
  // modelled for today's code (a difference is the model's mistake) and the planner's
  // cheapest (route_plan.h). Said in the events; nothing is changed by it.
  void tell_route() {
    namespace route = video::route;
    const GraphicsFigures figures = graphics_figures();
    told_way_ = figures.route;
    const std::uint8_t encode = encode_place_;
    const std::uint8_t own =
        figures.drawn_card != 0 ? route::card_index(inventory_, figures.drawn_card) : route::kProcessor;
    // The first card stands in where a device's card is not known.
    const std::uint8_t first = inventory_.card_count > 0 ? std::uint8_t{0} : route::kProcessor;
    route::Route taken{.encode = encode};
    std::string_view way;
    switch (figures.route) {
      case PictureRoute::Direct3dShared:
        way = "Direct3D, shared";
        inventory_.drawing = route::Drawing::OwnCard;
        taken.draw = card_place_;
        break;
      case PictureRoute::OpenGlDirect:
        way = "OpenGL, drawn shared";
        inventory_.drawing = route::Drawing::OwnCard;
        taken.draw = card_place_;
        break;
      case PictureRoute::OpenGlShared:
        way = "OpenGL, shared";
        inventory_.drawing = route::Drawing::OwnCard;
        taken.draw = card_place_;
        break;
      case PictureRoute::Direct3dReadback:
        way = "Direct3D, read back";
        inventory_.drawing = route::Drawing::OwnCard;
        taken.draw = own != route::kProcessor ? own : first;
        break;
      case PictureRoute::OpenGlReadback:
        way = "OpenGL, read back";
        inventory_.drawing = route::Drawing::OwnCard;
        taken.draw = first;
        break;
      case PictureRoute::OpenGlPixelBuffers:
        way = "OpenGL, pixel buffers";
        inventory_.drawing = route::Drawing::OwnCard;
        taken.draw = first;
        break;
      case PictureRoute::Direct2dProxy:
        way = "Direct2D on our texture";
        inventory_.drawing = route::Drawing::Movable;
        taken.draw = card_place_;
        break;
      case PictureRoute::Direct2dReadback:
        way = "Direct2D, read back";
        inventory_.drawing = route::Drawing::Movable;
        taken.draw = first;
        break;
      case PictureRoute::GdiCard:
        way = "GDI, painted parts uploaded";
        inventory_.drawing = route::Drawing::Processor;
        taken.draw = route::kProcessor;
        break;
      case PictureRoute::GdiMemory:
        way = "GDI, in memory";
        inventory_.drawing = route::Drawing::Processor;
        taken.draw = route::kProcessor;
        break;
      case PictureRoute::WindowRead:
        way = "window read";
        inventory_.drawing = route::Drawing::Processor;
        taken.draw = route::kProcessor;
        break;
      case PictureRoute::None:
        VideoBoard::instance().add_event("Route: not known (no way of taking pictures seen)");
        return;
    }
    inventory_.drawn_on = taken.draw;
    taken.compose = composer_ != nullptr ? card_place_ : route::kNowhere;
    taken.convert = composer_ != nullptr || picture_.shared ? card_place_ : route::kProcessor;
    const route::Costs& costs = route::seed_costs();
    VideoBoard::instance().add_event(std::format("Route taken: {} ({}; pictures by {})",
                                                 route::text(taken, inventory_),
                                                 route::cost_of(taken, inventory_, costs), way));
    tell_read_back(figures);
    // The model's rules for today assume the layout; a route that lost it is weighed as it is.
    route::Inventory as_taken = inventory_;
    as_taken.layout = taken.compose != route::kNowhere;
    if (const std::optional<route::Route> rules = route::today(as_taken); rules != taken) {
      VideoBoard::instance().add_event(
          std::format("Route: today's rules, as modelled, say {} - the model is wrong",
                      rules ? route::text(*rules, inventory_) : "none"));
    }
    if (taken.compose == route::kNowhere && setup_.layout) {
      VideoBoard::instance().add_event("Route: the layout is lost on this route");
    }
    const route::Plan planned = route::plan(inventory_, costs);
    if (planned.best) {
      VideoBoard::instance().add_event(
          std::format("Route planned: {} ({}, {} weighed){}{}", route::text(*planned.best, inventory_),
                      planned.best_cost, planned.weighed, planned.best_keeps_up ? "" : ", may not keep up",
                      *planned.best == taken ? ", the one taken" : ""));
    } else {
      VideoBoard::instance().add_event("Route planned: none built keeps the layout");
    }
    if (planned.unbuilt) {
      VideoBoard::instance().add_event(std::format(
          "Route not built yet: {} ({})", route::text(*planned.unbuilt, inventory_), planned.unbuilt_cost));
    }
  }

  // The visualizer's host: told about the card the picture is made on (zero copy) and the
  // layout, then started.
  void start_host(const video::VideoEncoder& encoder) {
    ID3D11Device* device = encoder.device();
    std::optional<std::uint64_t> card = encoder.card();
    // The software encoder: the picture made on a card all the same - a device of our own
    // on the first card (Windows' order: where Direct2D and painted visualizers' pictures
    // go), the layout composed and the colours converted there, the NV12 picture read back
    // once for the encoder (route planner, step 3: before, the layout was lost and every
    // picture copied whole in memory and converted on the processor).
    if (!encoder.hardware() && setup_.zero_copy && inventory_.card_count > 0) {
      const life_stages::Timed timed(Part::Converter, Way::SetUp);
      work_device_ = video::make_work_device(inventory_.cards.at(0).id);
      if (work_device_ != nullptr) {
        device = work_device_.Get();
        card = inventory_.cards.at(0).id;
        readback_.emplace(*device, setup_.width, setup_.height);
        VideoBoard::instance().add_event("Picture: made on the card, read back for the software encoder");
      }
    }
    // Zero copy: a visualizer drawing on that card hands its pictures over there, and they
    // are converted there.
    if (device != nullptr && card) {
      const life_stages::Timed timed(Part::Converter, Way::SetUp);
      on_card_ = std::make_unique<video::GpuNv12>(*device, setup_.width, setup_.height, depth_);
      card_place_ = video::route::card_index(inventory_, *card);
      // The visualizer's pictures come in textures made here, on that device
      // (core/video/gpu/shared_pictures.h: opened the other way round, they are never freed).
      ring_maker_.emplace(*device);
      host_.share_on_card(card);
    }
    // (10 bits come only from the card's conversion: the processor's makes 8.)
    if (depth_ == video::Depth::Ten && on_card_ == nullptr) {
      // (Told as the picture's failure on this device: its next stream there is 8-bit - format_for.)
      fail("HEVC 10-bit: the pictures could not be converted on the graphics card");
    }
    layout_device_ = device;
    start_layout(device);
    start_visualiser();
  }

  // The visualizer's host started at its place's size (or smaller, within its size limit), from
  // start_host and from take_switch.
  void start_visualiser() {
    holdings::set(holdings::Part::Visualizer, holdings::State::SettingUp, status_.visualiser);
    const life_stages::Timed timed(Part::Host, Way::SetUp);
    host_started_ = Clock::now();
    // (Smaller only where the layout scales it up: within a pixel budget, or at eighths.)
    if (composer_ != nullptr && setup_.draw_budget_kpx != 0) {
      const video::DrawnSize within =
          video::drawn_within(static_cast<std::uint32_t>(hosted_.cx), static_cast<std::uint32_t>(hosted_.cy),
                              setup_.draw_budget_kpx);
      drawn_ = SIZE{.cx = static_cast<LONG>(within.width), .cy = static_cast<LONG>(within.height)};
    } else {
      drawn_ = drawn_at(composer_ != nullptr ? std::clamp(setup_.draw_eighths, video::DrawScale::kLeast,
                                                          video::DrawScale::kWhole)
                                             : video::DrawScale::kWhole);
    }
    status_.drawn_width = static_cast<std::uint32_t>(drawn_.cx);
    status_.drawn_height = static_cast<std::uint32_t>(drawn_.cy);
    status_.draw_eighths = static_cast<std::uint32_t>(drawn_.cx) * video::DrawScale::kWhole /
                           static_cast<std::uint32_t>(std::max(hosted_.cx, 1L));
    host_.start(setup_.visualiser, drawn_.cx, drawn_.cy, static_cast<int>(target_fps()),
                setup_.frames_per_second);
    tell_raised_limit();
  }

  // A frame-rate limit of the visualizer's own, below the cast's rate, raised in the cast's copy of its
  // settings (own_limit.h): said once each time it is (hosted, its settings read again).
  void tell_raised_limit() {
    if (const std::optional<std::uint32_t> was = host_.take_raised_limit(); was) {
      const std::string said = std::format(
          "{}: its own refresh rate limit of {} is raised to {} for the cast (its settings are kept as "
          "they are). To cast it slower, set its FPS on the Visualizers page.",
          status_.visualiser, *was, setup_.frames_per_second);
      log(LogLevel::Info, "picture: {}", said);
      VideoBoard::instance().add_event("Picture: " + said);
    }
  }

  // The encoder is running: said in the log, the trace, the status and the events.
  void started(const video::VideoEncoder& encoder) {
    if (const std::optional<std::int32_t> answer = encoder.gpu_priority_result(); answer) {
      VideoBoard::instance().add_event(
          std::format("Picture: the encoder's device at GPU priority {} ({})", gpu_priority_,
                      *answer >= 0 ? std::string("taken")
                                   : std::format("refused, 0x{:08X}", static_cast<std::uint32_t>(*answer))));
    }
    log(LogLevel::Info, "picture: {}x{} at {} frames a second, {} kbit/s, encoder \"{}\" ({})", setup_.width,
        setup_.height, setup_.frames_per_second, setup_.kbps, encoder.name(),
        encoder.hardware() ? "hardware" : "software");
    VideoBoard::instance().add_event(
        std::format("Picture: never more than {} kbit/s ({})", ceiling(),
                    setup_.ceiling_kbps != 0 ? "as set" : "its level's ceiling"));
    if (!encoder.hardware() && setup_.effort != 0) {
      VideoBoard::instance().add_event(
          "Picture: software encoder, Speed fixed at Faster (slower: more CPU, little gain)");
    }
    status_.encoder = encoder.name();
    status_.hevc = codec_.load() == video::Codec::Hevc;
    status_.ten_bit = depth_ == video::Depth::Ten;
    status_.hardware = encoder.hardware();
    status_.gpu = encoder.gpu();
    status_.gpu_note = encoder.gpu_note();
    status_.settings_taken.assign(encoder.settings_taken().begin(), encoder.settings_taken().end());
    if (encoder.hardware()) {
      log(LogLevel::Info, "picture: encoder input {} ({})", encoder.gpu() ? "textures" : "memory",
          encoder.gpu_note());
    }
    status_.state = "running";
    take_route_inventory(encoder);
    trace::picture_start(status_.visualiser, encoder.name(), encoder.hardware(), setup_.width, setup_.height,
                         setup_.frames_per_second, setup_.kbps);
    VideoBoard::instance().add_event("Picture started: " + status_.visualiser + ", " + encoder.name());
    for (const std::string& other : encoder.passed_over()) {
      VideoBoard::instance().add_event("Picture: passed over - " + other);
    }
    // Google's limits (developers.google.com/cast/docs/media): H.264 to 1080p60 on
    // Chromecast Ultra and 3rd gen, 4K30 with Google TV; HEVC to 4K60 on both.
    constexpr std::uint32_t kH264Tallest = 1080;
    if (codec_.load() == video::Codec::H264 && setup_.height > kH264Tallest) {
      VideoBoard::instance().add_event(
          "Picture: H.264 above 1080p is past what most Chromecasts decode; use HEVC");
    }
  }

  // The unlisted switches, for tests and for finding out.
  void read_test_switches(video::VideoEncoder::Setup& encoding) {
    const fb2k::configStore::ptr store = fb2k::configStore::get();
    // The encoders of one vendor first - "VEN_10DE" NVIDIA, "VEN_8086" Intel, "VEN_1002" AMD.
    encoding.prefer_vendor = store->getConfigString("foo_out_chromecast.video.encoder_vendor", "")->c_str();
    // The software encoder only - as on a PC with no hardware one.
    encoding.allow_hardware = store->getConfigInt("foo_out_chromecast.video.encoder_software", 0) == 0;
    hardware_allowed_ = encoding.allow_hardware;
    encoding.software_fastest = true;
    // 0: keep_time off - every frame waits for the encoder (A/B tests).
    keep_time_on_ = store->getConfigInt("foo_out_chromecast.video.keep_time", 1) != 0;
    // 0: the link's stride off - the picture as before for a slow link (A/B tests).
    link_stride_on_ = store->getConfigInt("foo_out_chromecast.video.link_stride", 1) != 0;
    // The encoder's device's priority on its card (-7 to 7; 0: as Windows gives it).
    constexpr std::int64_t kMostPriority = 7;
    encoding.gpu_priority = static_cast<int>(std::clamp<std::int64_t>(
        store->getConfigInt("foo_out_chromecast.video.gpu_priority", 0), -kMostPriority, kMostPriority));
    gpu_priority_ = encoding.gpu_priority;
  }

  // The bits to encode at: 10 for HEVC when asked (depth_for), and only from textures - pictures
  // kept in memory are converted by the processor, which makes 8.
  [[nodiscard]] video::Depth depth_to_encode(const video::VideoEncoder::Setup& encoding) const {
    const video::Depth depth = depth_for(encoding.codec, setup_.depth);
    if (depth == video::Depth::Ten && !encoding.on_gpu) {
      VideoBoard::instance().add_event("Picture: HEVC 8-bit - 10 bits need Zero copy (Codec page)");
      return video::Depth::Eight;
    }
    return depth;
  }

  void work() {
    // (Before the encoder, so it ends after it: the time from the last line of this
    // function to here is the encoder's end.)
    struct EncoderEnd {
      std::optional<Clock::time_point> from;
      EncoderEnd() = default;
      ~EncoderEnd() {
        if (from) {
          life_stages::took(Part::Encoder, Way::LetGo, time_since(*from));
        }
        holdings::set(holdings::Part::Encoder, holdings::State::None);
      }
      EncoderEnd(const EncoderEnd&) = delete;
      EncoderEnd& operator=(const EncoderEnd&) = delete;
      EncoderEnd(EncoderEnd&&) = delete;
      EncoderEnd& operator=(EncoderEnd&&) = delete;
    } encoder_end;
    video::VideoEncoder encoder;
    video::VideoEncoder::Setup encoding;
    encoding.width = setup_.width;
    encoding.height = setup_.height;
    encoding.frames_per_second = setup_.frames_per_second;
    encoding.settings.kbps = setup_.kbps;
    encoding.settings.rate_control = setup_.rate_control;
    encoding.settings.quality = setup_.quality;
    encoding.settings.effort = setup_.effort;
    encoding.settings.keyframe_seconds = std::max<std::uint32_t>(setup_.keyframe_seconds, 1);
    encoding.settings.references = setup_.references;
    encoding.settings.level = setup_.level;
    encoding.settings.ceiling_kbps = setup_.ceiling_kbps;
    // Each frame out as soon as it is made: a picture that changes rarely must not
    // wait inside the encoder for the next one.
    encoding.settings.low_latency = true;
    // Pictures go to a hardware encoder as textures on its own graphics card.
    encoding.on_gpu = setup_.zero_copy;
    read_test_switches(encoding);
    encoding.codec = codec_.load();
    encoding.depth = depth_to_encode(encoding);
    encoding.ring = frame_ring_;
    pfc::string8 visualiser;
    if (!ui_element::g_get_name(visualiser, setup_.visualiser)) {
      visualiser = "(not installed)";
    }
    status_.visualiser = visualiser.c_str();
    status_.visualiser_id = setup_.visualiser;
    status_.width = setup_.width;
    status_.height = setup_.height;
    status_.frames_per_second = setup_.frames_per_second;
    status_.kbps = setup_.kbps;
    status_.stats = video::VideoStats(setup_.frames_per_second, setup_.width, setup_.height);
    status_.state = "starting";
    const Clock::time_point starting = Clock::now();
    holdings::set(holdings::Part::Encoder, holdings::State::SettingUp);
    const bool encoder_started = start_encoder(encoder, encoding);
    life_stages::took(Part::Encoder, Way::SetUp, time_since(starting));
    if (!encoder_started) {
      holdings::set(holdings::Part::Encoder, holdings::State::None, "it did not start");
      fail(encoder.problem());
    } else {
      VideoBoard::instance().add_event("Picture: encoder started in " +
                                       std::to_string(millis_since(starting)) + " ms");
      started(encoder);
    }
    report();
    // (To the events' file, a test aid: what the statistics weigh - the values as they
    // are gathered here, and the record a page is shown.)
    constexpr std::size_t kKilobyte = 1024;
    VideoBoard::instance().add_to_file(
        std::format("Statistics: {} KB of values gathered, {} KB shown to a page",
                    sizeof(Timings) / kKilobyte, sizeof(VideoStatus) / kKilobyte));
    // What our code holds on the heap as the picture begins (own_heap.h): a leak run reads
    // that it comes back to where it was.
    {
      const own_heap::Figures heap = own_heap::figures();
      VideoBoard::instance().add_to_file(std::format(
          "Ours on the heap at a picture's start: {} KB in {} blocks", heap.bytes / 1024, heap.blocks));
    }
    // What is still held from before this cast (see core/diagnostics/resource_ledger.h): to be nothing.
    VideoBoard::instance().add_event(std::format("Held at a cast's start: {}", resources::text()));
    second_started_ = Clock::now();
    open_seconds_file();
    blank();
    if (!failed_.load()) {
      learn_parameters_first(encoder);
    }
    start_host(encoder);
    // The picture in memory was wanted for the first keyframe (above); with pictures
    // converted on the card it is wanted again only if one comes in memory - 12.4 MB at
    // 2160p held all cast long for nothing, until 0.0.80.
    if (on_card_ != nullptr) {
      std::vector<std::byte>().swap(nv12_);
    }
    // From here the encoder is its own thread's: pictures are handed to it and the next
    // one is made meanwhile.
    std::optional<video::EncoderFeed> feed;
    if (!failed_.load()) {
      const life_stages::Timed timed(Part::EncoderThread, Way::SetUp);
      feed.emplace(encoder, timing().frame_duration(), [this] { encoder_spoke(); });
      feed_ = &*feed;
      make_guard();
    }
    life_stages::took(Part::All, Way::SetUp, time_since(began_));

    std::vector<Piece> taken;
    for (;;) {
      if (!next_work(taken)) {
        break;
      }
      apply_marks();
      take_asks();
      for (Piece& piece : taken) {
        take(piece);
        sound_buffers_.give(std::move(piece.samples));  // its sound is the visualizer's now
      }
      taken.clear();
      tell_holding();
      idle_when_quiet();
      if (!failed_.load()) {
        make_frames(frames_allowed());
        take_encoded(0);
      }
      next_wait_ = until_next_frame();
      if (!host_failure_told_ && host_.state() == VisualiserHost::State::Failed) {
        host_failure_told_ = true;
        fail(host_.problem());
      }
      if (Clock::now() - second_started_ >= kPublishEvery) {
        publish_second();
      }
    }
    ending_ = Clock::now();
    if (active_.frames != nullptr) {
      stream_over();
    }
    if (feed) {
      const life_stages::Timed timed(Part::EncoderThread, Way::LetGo);
      feed->stop();  // (gives what was handed over, and ends its thread)
      take_encoded(0);
    }
    feed_ = nullptr;
    feed.reset();
    tell_work_end();
    if (encoder_started) {
      holdings::set(holdings::Part::Encoder, holdings::State::LettingGo);
    }
    encoder_end.from = Clock::now();  // (the encoder ends as this function is left)
  }

  // When a pipeline without a stream is let go (core/timing/delays.h): so long after its
  // last stream while its output is open; so long after its output closed.
  [[nodiscard]] Clock::time_point rest_at() const FOC_REQUIRES(mutex_) {
    return orphaned_ ? *orphaned_ + delays::get(delays::Delay::PictureAfterOutput)
                     : streamless_since_ + delays::get(delays::Delay::PictureRest);
  }

  // The pipeline's and its encoder's rows (holdings.h): working for a stream, or kept -
  // why, and until when. Told when one of those changes, not every time round.
  void tell_holding() FOC_EXCLUDES(mutex_) {
    if (active_.stream != 0) {
      if (std::exchange(told_stream_, active_.stream) != active_.stream) {
        holdings::set(holdings::Part::Picture, holdings::State::InUse, "a stream");
        if (!failed_.load()) {
          holdings::set(holdings::Part::Encoder, holdings::State::InUse, status_.encoder);
        }
      }
      return;
    }
    told_stream_ = 0;
    Clock::time_point until;
    bool orphaned = false;
    {
      const MutexLock lock(mutex_);
      until = rest_at();
      orphaned = orphaned_.has_value();
    }
    if (std::exchange(told_until_, until) == until) {
      return;
    }
    const std::string_view why = orphaned ? "the output closed" : "no stream";
    holdings::set(holdings::Part::Picture, holdings::State::Kept, why, until);
    if (!failed_.load()) {
      holdings::set(holdings::Part::Encoder, holdings::State::Kept, why, until);
    }
  }

  // Waits for something to do and takes it. False when the thread is to end (stopping,
  // or resting: see rest_at).
  [[nodiscard]] bool next_work(std::vector<Piece>& taken) FOC_EXCLUDES(mutex_) {
    MutexLock lock(mutex_);
    if (incoming_.empty() && !stopping_ && !encoder_spoke_ && !switch_asked_ && !recompose_asked_) {
      // Until the next frame is due (or sound, a stream, a track arrives); idle: rarely;
      // with no stream and the visualizer idling there is nothing to do until the
      // pipeline is let go, and it is not woken before (a kept pipeline costs no cycle).
      std::chrono::milliseconds wait = idle_ ? kIdleTick : next_wait_;
      if (active_.stream == 0) {
        const std::chrono::milliseconds to_rest =
            std::max(std::chrono::milliseconds(1),
                     std::chrono::ceil<std::chrono::milliseconds>(rest_at() - Clock::now()));
        wait = idle_ ? to_rest : std::min(wait, to_rest);
      }
      (void)arrived_.wait_for(lock, wait);
    }
    encoder_spoke_ = false;
    if (stopping_) {
      return false;
    }
    // Decided under the lock begin_stream takes: no stream can slip in meanwhile.
    if (incoming_.empty() && active_.stream == 0 && Clock::now() >= rest_at()) {
      resting_.store(true);
      rested_orphaned_ = orphaned_.has_value();
      return false;
    }
    taken.swap(incoming_);  // (incoming_ gets the emptied list, its memory kept)
    std::ranges::move(marks_in_, std::back_inserter(marks_));
    marks_in_.clear();
    return true;
  }

  // The first frame whose time is at or after `at` sample frames into the stream.
  [[nodiscard]] std::uint64_t first_frame_at(std::uint64_t at) const noexcept {
    return timing().first_frame_at(at, active_.sample_rate);
  }

  // Applies the track changes whose time has come: one in a stream before the one being
  // made (or in none) at once; one in it at the frame where the track's sound begins,
  // where its elapsed time starts from 0.
  void apply_marks() {
    while (!marks_.empty()) {
      const TrackMark& mark = marks_.front();
      if (mark.stream != 0 && mark.stream == active_.stream) {
        const std::uint64_t frame = first_frame_at(mark.at);
        if (frame > frames_made_) {
          return;  // not yet: the frames before it are the previous track's
        }
        origin_frame_ = frame;
        origin_seconds_ = 0.0;
      } else if (mark.stream > active_.stream) {
        return;  // a stream this thread has not taken yet
      }
      host_.set_track(mark.track);
      if (wave_on_) {
        wave_host_.set_track(mark.track);
      }
      learn_track(mark.track);
      marks_.pop_front();
    }
  }

  // Where in its track the frame being made is.
  [[nodiscard]] double track_seconds() const noexcept {
    return origin_seconds_ + timing().seconds_of(frames_made_ - origin_frame_);
  }

  // The hosted visualizer's track position (a seekbar shows it): the frame's being made, told for
  // each one and staying there between them.
  void tell_position() {
    const double at = track_seconds();
    host_.set_position(at, false);
    if (wave_on_) {
      wave_host_.set_position(at, false);
    }
  }

  // One piece of what the output handed over.
  void take(Piece& piece) {
    if (piece.stream != active_.stream) {
      // Another stream starts (or none): the one before gets the frames still due
      // to it, and is closed.
      if (active_.frames != nullptr) {
        if (!failed_.load()) {
          make_frames(frames_due());
        }
        active_.frames->end();
        trace::picture_stream(active_.stream, false);
        life_stages::stream_ended();
        tell_frame_buffers();
        tell_stream_heap();
        tell_reads();
      }
      if (piece.stream != 0) {
        trace::picture_stream(piece.stream, true);
        ++status_.streams;
        life_stages::stream_began();
        stream_heap_from_ = own_heap::figures();
        stream_heap_since_ = Clock::now();
      }
      last_sent_ = video::SendFigures{};
      if (piece.stream == 0) {
        // No stream - a skip, a seek, a stop: what the frames and the sound are kept in
        // stays for the next stream, which after a skip comes within milliseconds (letting
        // go here made every skip hand back the frame ring's block and grow it again). It
        // goes only if none comes: the ring lets an empty block go after its calm, and
        // everything goes when the pipeline rests (no stream for its wait).
        streamless_since_ = Clock::now();
        CastTap::instance().cast_between();
      }
      if (active_.stream != 0) {
        save_summary(false);  // (a stream ended: kept, unless it added little)
      }
      const bool follows_song = active_.stream != 0 && piece.stream != 0;
      active_ = Piece{.stream = piece.stream,
                      .frames = piece.frames,
                      .sample_rate = piece.sample_rate,
                      .channels = piece.channels,
                      .samples = {},
                      .start_seconds = piece.start_seconds};
      sound_frames_ = 0;
      frames_made_ = 0;
      link_steps_.new_stream();
      start_most_ = 0;  // (start_stride: a new start)
      bridge_target_ = 0;
      bridge_rate(false);
      start_paced_ = 0;
      ahead_frame_ = kNoFrame;  // (a picture asked for ahead was for the stream before)
      origin_frame_ = 0;
      origin_seconds_ = piece.start_seconds;
      last_encoded_ = 0;
      keys_.stream_started();
      clock_.begin(seconds(Clock::now()), follows_song);
      host_.restart_clock(0.0);
      if (wave_on_) {
        wave_host_.restart_clock(0.0);
      }
      stream_began_ = Clock::now();
      apply_marks();  // tracks named while the stream before was written apply from here
      if (failed_.load() && active_.frames != nullptr) {
        active_.frames->end();
      }
    }
    if (piece.samples.empty() || active_.channels == 0 || active_.sample_rate == 0) {
      return;
    }
    last_sound_ = Clock::now();
    if (std::exchange(idle_, false)) {
      host_.set_idle(false);  // sound again: the visualizer draws in earnest
      if (wave_on_) {
        wave_host_.set_idle(false);
      }
      resumed_at_ = Clock::now();
      holdings::set(holdings::Part::Visualizer, holdings::State::InUse, "sound again");
    }
    host_.feed(piece.samples, active_.sample_rate, active_.channels,
               static_cast<double>(sound_frames_) / active_.sample_rate);
    if (sound_frames_ == 0) {
      first_sound_ = last_sound_;  // (start_stride's time counts from here)
    }
    sound_frames_ += piece.samples.size() / active_.channels;
  }

  // The picture's timing: every frame-to-time sum goes through it (frame_timing.h).
  [[nodiscard]] video::FrameTiming timing() const noexcept {
    return video::FrameTiming(setup_.frames_per_second);
  }

  // The frame number the sound's head has reached in the stream being written.
  [[nodiscard]] std::uint64_t frames_due() const noexcept {
    return timing().frames_over_by(sound_frames_, active_.sample_rate);
  }

  // The frame number frames may be made up to right now.
  //
  // The picture runs on its own smooth clock: a position in the stream that moves at
  // a steady speed, close to real time, about half a second behind the sound that
  // has arrived. The speed is nudged (0.9 to 1.1 of real time) to hold that distance,
  // and the visualiser's clock is set to the same position and speed, so that what
  // it draws and when frames are taken agree, and its clock never jumps. Frame n is
  // made when the clock passes n / rate. Only when the picture is far behind (a
  // stream's start, while the device's buffer is filled faster than real time) does
  // the clock jump ahead; the frames passed over repeat the picture.
  [[nodiscard]] std::uint64_t frames_allowed() {
    if (setup_.stepped) {
      catching_up_ = false;
      return stepped_until();
    }
    const video::PictureClock::Step step = clock_.step(seconds(Clock::now()), frames_due(), frames_made_);
    catching_up_ = step.catching_up;
    if (step.retold) {
      host_.set_clock(step.position, step.speed);  // the visualizer's clock with it
    }
    return step.until;
  }

  [[nodiscard]] static double seconds(Clock::time_point when) {
    return std::chrono::duration<double>(when.time_since_epoch()).count();
  }

  // Frames on demand: every frame the sound has reached may be made - a few at a turn,
  // so that sound arriving meanwhile is taken. Frames that would come too late are given
  // up (frames_given_up): held, the picture before stays - nothing drawn or encoded.
  // Each frame is drawn only once its sound has come as far as the visualizer reads
  // past its time (video::frames_with_their_sound).
  [[nodiscard]] std::uint64_t stepped_until() {
    constexpr std::uint64_t kTurnsPerSecond = 8;
    const GivenUp given_up = frames_given_up();
    while (active_.frames != nullptr && frames_made_ < given_up.until) {
      hold(HoldWhy::Late);
      ++(given_up.late ? stream_given_up_.late : stream_given_up_.gone);
      ++(given_up.late ? second_given_up_.late : second_given_up_.gone);
    }
    return std::min(frames_ready(),
                    frames_made_ + std::max<std::uint64_t>(setup_.frames_per_second / kTurnsPerSecond, 1));
  }

  // The first frame the device can still be sent in time, playing at `played` (frames of
  // its sound): start_rules::kPictureMarginMs ahead of it - for a frame to be made, put in
  // a fragment (about a second of sound) and fetched.
  [[nodiscard]] std::uint64_t needed_from(std::uint64_t played) const noexcept {
    constexpr std::uint64_t kMillisPerSecond = 1000;
    return timing().frames_over_by(
        played + ((start_rules::kPictureMarginMs * active_.sample_rate) / kMillisPerSecond),
        active_.sample_rate);
  }

  // How far ahead of the device's need (needed_from) the picture is made, in frames -
  // negative: behind it. None while the device does not play this stream yet.
  [[nodiscard]] std::optional<std::int64_t> ahead_of_need() const {
    const std::uint64_t played = active_.frames != nullptr ? active_.frames->played() : 0;
    if (played == 0) {
      return std::nullopt;
    }
    return static_cast<std::int64_t>(frames_made_) - static_cast<std::int64_t>(needed_from(played));
  }

  // The frames to give up rather than make: those the device would reach before they
  // could be sent (needed_from its position, which the output notes on the stream's
  // queue) and those that would read sound the host has written over (its room at the
  // most: core/video/host/audio_window.h). Nothing else: frames the device has not
  // reached are still shown however far behind the sound they are (a fragment sent
  // without them carries them in the next), and its buffer holds seconds.
  struct GivenUp {
    std::uint64_t until = 0;  // frames before it
    bool late = false;        // for the device's position (else for the sound)
  };
  [[nodiscard]] GivenUp frames_given_up() const {
    constexpr double kMicrosPerSecond = 1e6;
    GivenUp out;
    if (active_.frames == nullptr) {
      return out;
    }
    if (const std::uint64_t played = active_.frames->played();
        played > 0 && setup_.late_rule == Setup::LateRule::Device) {
      out.until = needed_from(played);
      out.late = true;
    } else if (setup_.late_rule == Setup::LateRule::BehindSound) {
      constexpr std::uint64_t kKeptSeconds = 10;  // (0.0.82: the host kept 12)
      const std::uint64_t kept = timing().frames_in(kKeptSeconds);
      out.until = frames_due() > kept ? frames_due() - kept : 0;
      out.late = true;
    }
    const ClockFigures clock = host_.clock_figures();
    if (clock.window.lost > 0) {
      const double back = static_cast<double>(clock.most_reach_back_us) / kMicrosPerSecond;
      const std::uint64_t gone = timing().frames_over_by(clock.window.lost_until + back) + 1;
      if (gone > out.until) {
        out.until = gone;
        out.late = false;
      }
    }
    return out;
  }

  // Frames on demand: those that may be made now - their sound come as far as the
  // visualizer reads past their time (video::frames_with_their_sound).
  [[nodiscard]] std::uint64_t frames_ready() const {
    return video::frames_with_their_sound(frames_due(), reach_seconds(), setup_.frames_per_second);
  }

  // How far past the time it is told the visualizer reads, as measured while it draws
  // (the host counts it: the built-in Oscilloscope 0.46-0.48 s, the Spectrum 0.14, the
  // Spectrum Analyzer 0.05, the Spectrogram 0.02); before it has read any sound (a
  // stream's first frame), a guess that covers those. At most 2 s (the sound's lead on
  // the device is 5 s at the least).
  [[nodiscard]] double reach_seconds() const {
    constexpr double kGuess = 0.5;
    constexpr double kMost = 2.0;
    constexpr double kMicrosPerSecond = 1e6;
    const std::uint32_t reach_us = host_.clock_figures().most_reach_us;
    return reach_us == 0 ? kGuess : std::min(reach_us / kMicrosPerSecond, kMost);
  }

  // Following the clock, a slot whose time has passed is given up; on demand, none is.
  [[nodiscard]] bool passed_over(std::uint64_t until) const noexcept {
    return frames_made_ + 1 < until && !setup_.stepped;
  }

  // How close to the device's need (ahead_of_need) the picture may come before frames are
  // held for time, and how far ahead counts as calm again (pace_stride). With a lead of 2 s
  // the sound itself is only about a second past the need (the output's buffer), so both
  // stay under that.
  static constexpr std::uint64_t kCushionMs = start_rules::kPictureCushionMs;  // (a device begins past it)
  static constexpr std::uint64_t kCalmAheadMs = 400;
  // However far the device's need is (a deep lead), the picture is held to this far behind
  // the sound: the visualizer's sound is kept for it (16 MB: 10 s at 192 kHz).
  static constexpr std::uint64_t kMostBehindSeconds = 8;

  // The encoder's pace (as learned) is a tenth or more past what the stride in use needs:
  // the picture gains on the device's need by itself, and nothing is held for a cushion
  // (a device that began with the picture just past its need - a skip played in its queue
  // - got a 0.23 s still from those holds where the picture was gaining 17 frames a second).
  // (The slower of the picture's own way, as learn_pace has it, and the encoder's pace while
  // pictures wait for it: the first alone reads fast under load - frames are held, not
  // waited for, while the encoder is busy.)
  [[nodiscard]] bool gaining() const noexcept {
    constexpr std::uint64_t kTenths = 10;
    constexpr std::uint64_t kNeededTenths = 11;
    constexpr std::uint64_t kMicrosPerSecond = 1'000'000;
    const std::uint64_t cost = std::max(picture_cost_us_, feed_ != nullptr ? feed_->pace_us() : 0U);
    return picture_cost_us_ != 0 &&
           kTenths * kMicrosPerSecond * stride_now_ >= kNeededTenths * cost * setup_.frames_per_second;
  }

  [[nodiscard]] std::int64_t frames_in_ms(std::uint64_t milliseconds) const noexcept {
    constexpr std::uint64_t kMillisPerSecond = 1000;
    return static_cast<std::int64_t>((milliseconds * setup_.frames_per_second) / kMillisPerSecond);
  }

  // Frames on demand, the device playing and the picture within kCushionMs of what it
  // needs (or kMostBehindSeconds behind the sound) with the encoder still busy with the
  // picture before: this slot is held rather than waited for. The encoder gets as many
  // pictures as it can take, the frames between them are held (not drawn, not encoded),
  // and the picture keeps ahead of the device: a slower encoder - its card busy with other
  // work, a slower setting - shows fewer new pictures instead of a picture that falls
  // behind until the device stops to wait for it (2026-12-05, the user's TV: an encoder
  // ten times slower for 49 s, the picture 32 s behind, the device buffering every 3 s).
  // Ahead, nothing changes: every frame waits for the encoder. Measured against the
  // device's need, not the sound's head (0.0.91): a start hands over seconds of sound at
  // once, and held against that the picture stood still for its first 1.5 s (0.0.92).
  // While the device does not play yet nothing is held for time: it waits for the picture
  // (start_rules), and the start's stride brings it there (start_stride).
  [[nodiscard]] bool keep_time() {
    if (!keep_time_on_ || !setup_.stepped || feed_ == nullptr) {
      return false;
    }
    const std::optional<std::int64_t> ahead = ahead_of_need();
    const bool near_need = ahead && *ahead < frames_in_ms(kCushionMs) && !gaining();
    const bool far_behind = frames_due() > frames_made_ + timing().frames_in(kMostBehindSeconds);
    if ((!near_need && !far_behind) || !feed_->busy()) {
      return false;
    }
    ++kept_time_.held;
    ++kept_time_.stream;
    ++second_.kept_time;
    kept_time_.active = true;
    return true;
  }

  // Once a second, frames on demand: while the encoder cannot keep up, one frame in the
  // stride gets a new picture and the others are held - evenly, so the picture moves at a
  // steady lower rate instead of in bursts between long stills (measured with keep_time
  // alone under load: 10 new pictures a second, stills of 750-900 ms). The rules - raised
  // while the picture falls behind, lowered after calms, halved once the encoder is quick
  // again - are stride_steps.h's.
  // (Measured against the device's need, as keep_time: falling behind is the picture
  // within kCushionMs of it while more could be made - not waiting for its sound - or
  // kMostBehindSeconds behind the sound, or a quarter of the second's frames held busy;
  // calm is kCalmAheadMs ahead, or as far as the sound lets it, none held busy. While the
  // device does not play yet the start's stride is the one in use: start_stride.)
  void pace_stride() {
    constexpr std::uint32_t kBusyShare = 4;
    constexpr std::uint32_t kMillisPerSecond = 1000;
    if (!keep_time_on_ || !setup_.stepped) {
      return;
    }
    const std::optional<std::int64_t> ahead = ahead_of_need();
    if (!ahead) {
      second_.stride = stride_now_;
      status_.stride = stride_now_;
      return;
    }
    // (Every frame: a quarter of them held busy - not a moment's few; paced: any.)
    const std::uint32_t busy_limit = stride_steps_.stride() == 1 ? setup_.frames_per_second / kBusyShare : 1;
    const bool far_behind = second_.behind_ms >= kMostBehindSeconds * kMillisPerSecond;
    // (frames_ready reads the copy's clock figures under its lock: once a second here.)
    const bool as_far_as_sound =
        frames_made_ + static_cast<std::uint64_t>(frames_in_ms(kCushionMs)) >= frames_ready();
    const bool falling_behind = (*ahead < frames_in_ms(kCushionMs) && !as_far_as_sound && !gaining()) ||
                                far_behind || second_.kept_time >= busy_limit;
    const bool calm =
        (*ahead >= frames_in_ms(kCalmAheadMs) || as_far_as_sound) && !far_behind && second_.kept_time == 0;
    step_stride(falling_behind, calm);
  }

  void step_stride(bool falling_behind, bool calm) {
    const std::uint32_t before = stride_steps_.stride();
    const video::StrideSteps::Why why =
        stride_steps_.second(video::StrideSteps::Second{.falling_behind = falling_behind,
                                                        .calm = calm,
                                                        .frames_per_second = setup_.frames_per_second,
                                                        .encoded = second_.frames - second_.repeats,
                                                        .longest_call_us = second_.longest_encode_us});
    const std::uint32_t stride = stride_steps_.stride();
    second_.stride = stride;
    status_.stride = stride;
    if (stride == before) {
      return;
    }
    trace::adapt(
        "stride", before, stride,
        why == video::StrideSteps::Why::Behind ? "the encoder fell behind" : "the encoder is quick again",
        stage_second_.draw_mean_us(), stage_second_.encode_mean_us(), second_.new_pictures);
    if (stride == 1) {
      VideoBoard::instance().add_event("Picture: every frame new again");
    } else if (why == video::StrideSteps::Why::Behind) {
      VideoBoard::instance().add_event(
          std::format("Picture: 1 frame in {} new ({}/s): what the encoder keeps up with", stride,
                      setup_.frames_per_second / stride));
    } else if (why == video::StrideSteps::Why::CauseGone) {
      VideoBoard::instance().add_event(
          std::format("Picture: 1 frame in {} new ({}/s): the encoder is quick again", stride,
                      setup_.frames_per_second / stride));
    }
  }

  // Once a second, frames on demand, while the device plays: the link's stride (link_steps.h). The
  // link delivering less than real time - and the sound would stop with the picture - fewer new
  // pictures, so that the stream is lighter; back up a third at a time once the link has room. Told
  // with what the link carried against what the stream needs.
  void pace_link() {
    constexpr double kKilobitsPerMegabit = 1000.0;
    if (!keep_time_on_ || !setup_.stepped || active_.frames == nullptr) {
      return;
    }
    const video::VideoFrames& frames = *active_.frames;
    if (frames.played() == 0) {
      return;  // the device does not play this stream yet: the start's own rules
    }
    const std::uint32_t before = link_steps_.stride();
    const video::LinkSteps::Why why = link_steps_.second(
        {.at_ms = static_cast<std::uint64_t>(
             std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count()),
         .sent_bytes = frames.sent_bytes(),
         .sent_sound = frames.sent_sound(),
         .delivered_bytes = frames.delivered_bytes(),
         .played_sound = frames.played(),
         .ours_ms = frames.ours_ms(),
         .stalls = frames.stalls(),
         .sample_rate = active_.sample_rate});
    if (!link_stride_on_) {
      return;  // (the test switch: measured, for the seconds file, never used)
    }
    const std::uint32_t stride = link_steps_.stride();
    second_.stride = std::max(stride_steps_.stride(), stride);  // (the two the second is told with)
    status_.stride = second_.stride;
    if (why == video::LinkSteps::Why::None) {
      return;
    }
    const double carried = static_cast<double>(link_steps_.carried_kbps()) / kKilobitsPerMegabit;
    const double needed = static_cast<double>(link_steps_.stream_kbps()) / kKilobitsPerMegabit;
    trace::adapt("link_stride", before, stride,
                 why == video::LinkSteps::Why::Short ? "the link carries less than the stream"
                                                     : "the link has room again",
                 stage_second_.draw_mean_us(), stage_second_.encode_mean_us(), second_.new_pictures);
    if (why == video::LinkSteps::Why::Short) {
      // What would fit, from every frame new: the picture's bitrate as set, less what the link is
      // short of - the sound's share as it was, and a sixth to spare.
      constexpr double kSpare = 0.85;
      std::string fits;
      if (const double set = static_cast<double>(kbps_set()) / kKilobitsPerMegabit;
          before == 1 && set > 0.0) {
        const double sound = std::max(0.0, needed - set);
        if (const double picture = (carried * kSpare) - sound; picture > 0.0 && picture < set) {
          fits = std::format(". A bitrate of {:.1f} Mbit/s or less fits it", picture);
        }
      }
      VideoBoard::instance().add_event(
          std::format("Picture: 1 frame in {} new ({}/s): the link carries {:.1f} Mbit/s of a {:.1f} Mbit/s "
                      "stream{}",
                      stride, setup_.frames_per_second / stride, carried, needed, fits));
    } else if (stride == 1) {
      VideoBoard::instance().add_event(
          std::format("Picture: every frame new again: the link has room ({:.1f} Mbit/s carried)", carried));
    } else {
      VideoBoard::instance().add_event(
          std::format("Picture: 1 frame in {} new ({}/s): the link has room again", stride,
                      setup_.frames_per_second / stride));
    }
  }

  // Once a second: how far ahead of the device's need the picture is, and the encoder's pace
  // (the seconds file, the trace, the Video page).
  void note_ahead() {
    constexpr std::int64_t kMillisPerSecond = 1000;
    constexpr double kMicrosPerSecond = 1e6;
    const std::optional<std::int64_t> ahead = ahead_of_need();
    second_.ahead_ms = ahead ? static_cast<std::int32_t>((*ahead * kMillisPerSecond) /
                                                         static_cast<std::int64_t>(setup_.frames_per_second))
                             : trace::kNotPlaying;
    // (The encoder's own pace while frames wait for it - shown only for a second it limited:
    // frames held busy, or 1 in k; else 0, it keeps up. Unlimited it reads its queue's room,
    // not its pace: 70-816 a second, measured 2026-12-06.)
    const std::uint32_t encoder_us = feed_ != nullptr ? feed_->pace_us() : 0;
    const bool limited = second_.kept_time > 0 || stride_now_ > 1;
    if (!limited) {
      second_.encoder_pace = 0;
    } else if (encoder_us != 0) {
      second_.encoder_pace = static_cast<std::uint32_t>(kMicrosPerSecond / encoder_us);
    } else {
      second_.encoder_pace = status_.encoder_pace;  // (1 in k keeps it up now: the pace it had)
    }
    status_.ahead_ms = second_.ahead_ms;
    status_.encoder_pace = second_.encoder_pace;
    // The Chromecast page's buffer strip: how far ahead of what plays the picture is made (its need is
    // the picture margin further on).
    StatusBoard::instance().note_picture_ahead(
        second_.ahead_ms == trace::kNotPlaying
            ? trace::kNotPlaying
            : second_.ahead_ms + static_cast<std::int32_t>(start_rules::kPictureMarginMs));
  }

  // A stream's start, frames on demand, the device not playing it yet: one frame in this
  // many gets a new picture until the picture is made kCushionMs past what the device will
  // need as it begins (start_rules::kPictureMarginMs) - the fewest that get it there within
  // kStartWithin of the stream's first sound at the encoder's pace (picture_pace.h). 1
  // otherwise. (From the first sound, not the stream's announcement: in the simulator that
  // came 4 s before any sound, and the time was gone before a frame was made: 1 in 3.)
  // Measured 2026-12-05 (the cast simulator, 2160p60 HEVC Better, ~80 pictures a second):
  // the device began with 1.3 s of picture and a 0.7 s still followed a second in, every
  // start; Faster (~160 a second) got there with every frame.
  [[nodiscard]] std::uint32_t start_stride() {
    constexpr std::chrono::milliseconds kStartWithin{1200};
    // (30 a second at 60: beyond that the device's start waits for the picture - at ~75
    // pictures a second ~0.1 s later than it began before; 1 in 3 got there no sooner.)
    constexpr std::uint32_t kMostStartStride = 2;
    if (!start_on()) {
      return 1;
    }
    const auto left =
        std::chrono::duration_cast<std::chrono::microseconds>(first_sound_ + kStartWithin - Clock::now());
    const std::uint32_t stride =
        video::start_stride(frames_made_, start_target(), picture_cost_us_, left, kMostStartStride);
    start_most_ = std::max(start_most_, stride);
    return stride;
  }

  // Sound sent ahead for a restart (VideoPipeline::bridge): the stride that brings the picture
  // as far ahead as the sound, in the time the sound takes - by the same reckoning as a
  // start's, at the pace learned (picture_cost_us_). Further than a start's goes: a few
  // seconds played with fewer new pictures, against the sound waiting for every one of them.
  [[nodiscard]] std::uint32_t bridge_stride() {
    constexpr std::uint32_t kMostBridgeStride = 12;
    constexpr std::uint32_t kLow = 0xFFFFFFFF;
    if (const std::uint64_t asked = bridge_ask_.exchange(0); asked != 0) {
      const auto cover_ms = static_cast<std::uint32_t>((asked >> kBridgeCoverShift) & (kLow >> 1U));
      const auto within_ms = static_cast<std::uint32_t>(asked & kLow);
      tell_bridge();  // (one before it, if any)
      bridge_target_ = cover_ms == 0 ? 0 : frames_made_ + static_cast<std::uint64_t>(frames_in_ms(cover_ms));
      bridge_began_ = Clock::now();
      bridge_until_ = bridge_began_ + std::chrono::milliseconds(within_ms);
      bridge_rate(bridge_target_ != 0);
    }
    if (bridge_target_ == 0) {
      return 1;
    }
    if (frames_made_ >= bridge_target_) {
      tell_bridge();
      return 1;
    }
    const auto left = std::chrono::duration_cast<std::chrono::microseconds>(bridge_until_ - Clock::now());
    const std::uint32_t stride =
        video::start_stride(frames_made_, bridge_target_, picture_cost_us_, left, kMostBridgeStride);
    bridge_most_ = std::max(bridge_most_, stride);
    return stride;
  }

  void tell_bridge() {
    if (bridge_target_ != 0) {
      constexpr double kMicrosPerSecond = 1e6;
      VideoBoard::instance().add_event(std::format(
          "Picture: restart: up to 1 frame in {} new for {:.2f} s, made to {:.2f} s; ~{}/s made{}",
          std::max(bridge_most_, 1U), std::chrono::duration<double>(Clock::now() - bridge_began_).count(),
          timing().seconds_of(frames_made_),
          picture_cost_us_ == 0 ? 0 : static_cast<std::uint32_t>(kMicrosPerSecond / picture_cost_us_),
          bridge_kbps_ != 0 ? std::format(" at {} kbit/s", bridge_kbps_) : std::string()));
    }
    bridge_target_ = 0;
    bridge_most_ = 0;
    bridge_rate(false);
  }

  // The bitrate while sound is sent ahead for a restart: a quarter of what the picture has
  // been making (the most of the last seconds; a light picture stays under the bitrate set),
  // since the device is to take seconds of picture ahead of its playing, fast. Not under
  // kLeastBridgeKbps nor over the one set.
  [[nodiscard]] std::uint32_t bridge_kbps() const noexcept {
    constexpr std::uint32_t kLeastBridgeKbps = 1000;
    constexpr std::size_t kSecondsBack = 3;
    std::uint32_t made = 0;
    for (std::size_t ago = 0; ago < std::min<std::uint64_t>(status_.stats.seconds(), kSecondsBack); ++ago) {
      made = std::max(made, status_.stats.kbps_seconds_ago(ago));
    }
    const std::uint32_t from = made != 0 ? std::min(made, setup_.kbps) : setup_.kbps;
    return std::max(from / 4, std::min(setup_.kbps, kLeastBridgeKbps));
  }

  // A target bitrate (the only one that can move while the stream runs) follows the bridge:
  // lower while it lasts, as set after.
  void bridge_rate(bool bridging) noexcept {
    if (capped() && guard_.has_value()) {
      bridge_kbps_ = bridging ? bridge_kbps() : 0;
      guard_->follow(bridging ? bridge_kbps_ : setup_.kbps, video::RateGuard::quantiser_of(setup_.quality));
    }
  }

  [[nodiscard]] std::uint64_t start_target() const noexcept {
    return static_cast<std::uint64_t>(frames_in_ms(start_rules::kPictureStartAheadMs));
  }

  // The start is on: frames on demand, the device not playing yet, the picture short of
  // start_target.
  [[nodiscard]] bool start_on() const noexcept {
    return keep_time_on_ && setup_.stepped && active_.frames != nullptr && active_.frames->played() == 0 &&
           frames_made_ < start_target();
  }

  // The frame's stride: the start's while it is on, else pace_stride's; and once a start
  // that used a stride of its own is over, it is told (once a stream).
  // The new pictures a second the visualizer is asked for: its FPS target (the Visualizers
  // page), or the frame rate.
  [[nodiscard]] std::uint32_t target_fps() const noexcept {
    return setup_.draw_fps != 0 && setup_.draw_fps < setup_.frames_per_second ? setup_.draw_fps
                                                                              : setup_.frames_per_second;
  }

  // On demand, one frame in this many at least gets a new picture: the target's (60 a second
  // at 30: 1 in 2).
  [[nodiscard]] std::uint32_t forced_stride() const noexcept {
    const std::uint32_t target = std::max(target_fps(), 1U);
    return (setup_.frames_per_second + target - 1) / target;
  }

  // The visualizer's cast so far, with its per-frame marks as of now (a digest each: only
  // when a page looks, or once when it is saved).
  // While a page reads the cast visualizer's live figures (its row ~12 times a second): them,
  // between the once-a-second reports - no more often than that, and not otherwise.
  void publish_live() {
    constexpr std::chrono::milliseconds kLiveEvery{83};
    VideoBoard& board = VideoBoard::instance();
    if (!board.live_wanted()) {
      return;
    }
    const Clock::time_point now = Clock::now();
    if (now - live_published_ < kLiveEvery) {
      return;
    }
    live_published_ = now;
    board.publish_live(summary_now());
  }

  [[nodiscard]] video::VisualizerSummary summary_now() const {
    video::VisualizerSummary summary = summary_;
    summary.width = static_cast<std::uint32_t>(drawn_.cx);
    summary.height = static_cast<std::uint32_t>(drawn_.cy);
    summary.target_fps = target_fps();
    summary.route = static_cast<std::uint32_t>(status_.graphics.route);
    summary.refused = refused_of(status_.graphics);
    summary.drawn_vendor = vendor_of(status_.graphics.drawn_card);
    const auto marks_of = [](const video::StageTiming& timing) {
      video::VisualizerSummary::Marks marks{};
      const video::StageDigest digest = timing.digest();
      std::ranges::copy(digest.marks, marks.begin());
      return marks;
    };
    summary.draw = marks_of(timings_.draw);
    summary.encoder = marks_of(timings_.encoder_time);
    summary.frame = marks_of(timings_.frame);
    return summary;
  }

  // Kept for the Visualizers page (the visualizer's last cast): when the pipeline ends, and
  // when a stream ends if it added half a minute or more since the last save.
  void save_summary(bool ending) {
    constexpr std::uint32_t kWorthSaving = 30;
    if (summary_.seconds == 0 || (!ending && summary_.seconds < summary_saved_seconds_ + kWorthSaving)) {
      return;
    }
    summary_saved_seconds_ = summary_.seconds;
    visualizers::save_summary(setup_.visualiser, summary_now());
  }

  // On demand: the visualizer's own drawing for this frame - the ask to its new picture, less
  // our taking it (for the Visualizers page).
  void note_drawing(std::uint32_t asked_us, bool fresh) {
    if (setup_.stepped && fresh) {
      const std::uint32_t drew = asked_us > picture_.read_micros ? asked_us - picture_.read_micros : asked_us;
      timings_.draw.record(drew);
      ++stage_second_.draws;
      stage_second_.draw_us += drew;
    }
  }

  // A second of the stream for the visualizer's summary: counted, with its new pictures, and
  // whether it fell short of the target.
  void count_summary_second() {
    if (active_.stream == 0 || idle_ || second_.frames == 0) {
      return;
    }
    ++summary_.seconds;
    summary_.new_pictures += second_.new_pictures;
    summary_.late_seconds +=
        video::VisualizerSummary::late_second(second_.new_pictures, target_fps()) ? 1 : 0;
  }

  // At the end of the pipeline's work: what the stream came to, told and kept.
  void tell_work_end() {
    note_kept_time(true);
    tell_steps();
    save_summary(true);
  }

  void choose_stride() {
    stride_now_ = std::max({stride_steps_.stride(), link_stride_on_ ? link_steps_.stride() : 1U,
                            start_stride(), bridge_stride(), forced_stride(), draw_rate_.step()});
    if (start_most_ > 1 && !start_on()) {
      constexpr double kMicrosPerSecond = 1e6;
      VideoBoard::instance().add_event(std::format(
          "Picture: start: up to 1 frame in {} new ({} held) until made to {:.2f} s, {:.2f} s after the "
          "first "
          "sound{}; ~{}/s made",
          start_most_, start_paced_, timing().seconds_of(frames_made_),
          std::chrono::duration<double>(Clock::now() - first_sound_).count(),
          frames_made_ < start_target() ? " (device began first)" : "",
          picture_cost_us_ == 0 ? 0 : static_cast<std::uint32_t>(kMicrosPerSecond / picture_cost_us_)));
      start_most_ = 0;
    }
  }

  // The encoder's pace, learned from pictures made back to back - more frames due at once in
  // this turn: the next is asked for straight after - and not from a stream's first (its
  // keyframe, the visualizer's first draw). Kept from stream to stream: the next start's.
  void learn_pace(Clock::time_point began, std::uint64_t until) {
    if (frames_made_ <= 1 || frames_made_ >= until) {
      return;
    }
    picture_cost_us_ = video::learn_cost(picture_cost_us_, micros_since(began));
  }

  // After a long stretch the encoder could not keep up with: what would carry more pictures
  // here - once a pipeline, in the events and on the Video page.
  void suggest(std::uint32_t seconds, std::uint64_t rate) {
    constexpr std::uint32_t kLong = 10;
    constexpr std::uint32_t kBetter = 67;  // effort: the encoders' top level
    constexpr std::uint32_t kBalanced = 33;
    if (seconds < kLong || !status_.suggestion.empty()) {
      return;
    }
    std::string speed;
    const std::uint32_t effort = status_.hardware ? setup_.effort : 0;  // (software: Faster as it is)
    if (effort >= kBetter) {
      speed = "Speed Balanced or Faster, ";
    } else if (effort >= kBalanced) {
      speed = "Speed Faster, ";
    }
    status_.suggestion = std::format(
        "Encoder kept up with {} of {}/s for {} s: try {}a smaller Size or fewer Frames/s (a busy graphics "
        "card "
        "slows it too)",
        rate, setup_.frames_per_second, seconds, speed);
    VideoBoard::instance().add_event("Picture: suggestion - " + status_.suggestion);
  }

  // Once a second: an episode of keeping time goes on while its seconds hold frames for
  // it, and is told at the first second that holds none (or at the end).
  void note_kept_time(bool ending) {
    if (second_.kept_time != 0 && !ending) {
      ++kept_time_.seconds;
      kept_time_.encoded += second_.frames - second_.repeats;
      return;
    }
    if (!kept_time_.active) {
      return;
    }
    const std::uint64_t rate = kept_time_.seconds == 0 ? 0 : kept_time_.encoded / kept_time_.seconds;
    VideoBoard::instance().add_event(
        std::format("Picture: encoder behind for {} s; {} frames held to keep time ({} new/s meanwhile)",
                    kept_time_.seconds, kept_time_.held, rate));
    suggest(kept_time_.seconds, rate);
    kept_time_ = KeptTime{.stream = kept_time_.stream, .episodes = kept_time_.episodes + 1};
  }

  // Frames on demand: the visualizer's clocks stand at the middle of this frame's time
  // on screen, and the one picture it draws there is waited for - not for long: with
  // none in time the frame repeats, and while the visualizer answers nothing (starting
  // up, loading) the frames after it wait a frame's time each, no more: the picture
  // repeats at the pace it would live, and does not run ahead of a visualizer that is
  // about to draw.
  std::uint32_t step_host() {
    constexpr std::chrono::milliseconds kPatience{100};
    if (!setup_.stepped) {
      return 0;
    }
    const Clock::time_point asked = Clock::now();
    const double time = timing().middle_of(frames_made_);
    std::uint64_t before = 0;
    if (ahead_frame_ == frames_made_) {
      before = ahead_before_;  // asked for while the frame before was encoded (ask_ahead)
    } else {
      before = host_.step(time);
      ++steps_.asked;
    }
    ahead_frame_ = kNoFrame;
    const VisualiserHost::Answer answer = host_.wait_picture(
        before, time,
        steps_.answers ? kPatience
                       : std::chrono::duration_cast<std::chrono::milliseconds>(timing().frame_duration()));
    steps_.answers = answer == VisualiserHost::Answer::Drawn;
    steps_.came += steps_.answers ? 1 : 0;
    count_answer(answer, before);
    const std::uint32_t took = micros_since(asked);
    steps_.waited_us += took;
    timings_.ask.record(took);
    return took;
  }

  // The picture to the encoder: converted on the card - there, or read back for an encoder
  // that takes pictures from memory - or in memory; black when there is none yet (the
  // memory's picture is made only when wanted).
  [[nodiscard]] bool give_picture(bool key) {
    if (card_picture_ != nullptr && readback_) {
      const Clock::time_point reading = Clock::now();
      if (readback_->read(*card_picture_, nv12_)) {
        timings_.readback.record(micros_since(reading));
        moved::add(moved::Stage::Convert, nv12_.size());
        return feed_->give(nv12_, key, quantiser(key));
      }
    } else if (card_picture_ != nullptr) {
      return feed_->give(*card_picture_, key, quantiser(key));
    }
    if (nv12_.empty()) {
      blank();
    }
    return feed_->give(nv12_, key, quantiser(key));
  }

  // Frames on demand: the next frame's picture asked for now, so that the visualizer
  // draws it while this frame is given to the encoder - one after the other they took
  // the sum of both (at 2160p HEVC ~7 ms to draw and ~12 for the encoder to take the
  // next picture: ~13 ms a frame), side by side the slower of them. Only for a frame
  // before `until`, whose sound has come: never a picture drawn from sound not there
  // yet. (Asked for and then not made - the frames held, a stream ended - it is asked
  // for again when its turn comes.)
  void ask_ahead(std::uint64_t until) {
    // (Paced, the next frame to get a picture is the stride's next; keeping time while the
    // encoder is busy, the next may well be held: a picture drawn for it would be wasted.)
    // (frames_ready() only when paced: it reads the copy's clock figures under the lock the
    // copy holds while it reads its sound - measured +1.6 % on the hand-over when asked every
    // frame, 2026-12-05.)
    const std::uint64_t next = ((frames_made_ + stride_now_ - 1) / stride_now_) * stride_now_;
    if (!setup_.stepped || kept_time_.active ||
        (next >= until && (stride_now_ == 1 || next >= frames_ready()))) {
      return;
    }
    ahead_before_ = host_.step(timing().middle_of(next));
    ahead_frame_ = next;
    ++steps_.asked;
    ++steps_.ahead;
  }

  // Frames on demand: how an ask ended, for the visualizer's answers (watch_answers). One that got
  // none in time is unanswered only if none came before the next ask either - one that came late is
  // a slow drawing (DrawScale's and DrawRate's); and none are counted until the visualizer has drawn
  // (starting up, loading). `before`: the newest picture as it was asked.
  void count_answer(VisualiserHost::Answer answer, std::uint64_t before) {
    if (unanswered_before_ != kNoFrame) {
      answers_second_.unanswered += before > unanswered_before_ ? 0 : 1;
      unanswered_before_ = kNoFrame;
    }
    if (steps_.came <= answers_from_) {
      return;
    }
    ++answers_second_.asked;
    if (answer == VisualiserHost::Answer::Declined) {
      ++answers_second_.declined;
    } else if (answer == VisualiserHost::Answer::None) {
      unanswered_before_ = before;
    }
  }

  // Once a second: the visualizer's answers kept for its summary and judged (answer_watch.h); a
  // kind of trouble that begins is told in the events and the Console, with what to do about it.
  void watch_answers() {
    const video::Answers second = std::exchange(answers_second_, video::Answers{});
    if (second.asked == 0) {
      return;
    }
    summary_.answers += second;
    const std::optional<video::AnswerWatch::Told> told = answer_watch_.second(second);
    if (!told) {
      return;
    }
    constexpr std::uint64_t kWhole = 100;
    const video::Answers& over = told->over;
    // In the stream's time (the window's wall seconds run faster at a start, which makes frames ahead):
    // the frames asked a second at this stride, and the share of them drawn.
    const std::uint64_t asked_rate = setup_.frames_per_second / std::max(stride_now_, 1U);
    const std::uint64_t drew = over.asked - over.declined - over.unanswered;
    const std::uint64_t drew_rate = ((asked_rate * drew) + (over.asked / 2)) / over.asked;
    const std::string said =
        told->trouble == video::AnswerWatch::Trouble::OwnPace
            ? std::format(
                  "{} keeps a pace of its own: it drew {}% of the frames asked of it (about {} a "
                  "second of {}) and declined {}% (they repeat). For every frame, set its own frame "
                  "rate or refresh limit to {} or more.",
                  status_.visualiser, (drew * kWhole) / over.asked, drew_rate, asked_rate,
                  (over.declined * kWhole) / over.asked, target_fps())
            : std::format(
                  "{} gave no picture for {}% of the frames asked of it, and did not decline them "
                  "(they repeat): it does not draw when asked - a gap in how it is hosted, not a "
                  "setting of its own. It drew about {} a second of {}.",
                  status_.visualiser, (over.unanswered * kWhole) / over.asked, drew_rate, asked_rate);
    log(LogLevel::Warning, "picture: {}", said);
    VideoBoard::instance().add_event("Picture: " + said);
  }

  // The card's maker (its PCI vendor) for a card id of video::card_id; 0: not one listed.
  [[nodiscard]] std::uint32_t vendor_of(std::uint64_t card) const noexcept {
    const std::uint8_t place =
        card != 0 ? video::route::card_index(inventory_, card) : video::route::kProcessor;
    return place < inventory_.card_count ? inventory_.cards.at(place).vendor : 0;
  }

  // Why this visualizer's pictures were read back instead of shared on the card (copy_graphics'
  // ShareRefused: 1 another card, 2 no sharing), where its route says they were; else 0. (The copy
  // keeps the latest refusal of any visualizer: only a route that can be refused takes it.)
  [[nodiscard]] static std::uint32_t refused_of(const GraphicsFigures& figures) noexcept {
    const bool refusable = figures.route == PictureRoute::Direct3dReadback ||
                           figures.route == PictureRoute::Direct2dReadback ||
                           figures.route == PictureRoute::OpenGlReadback;
    return refusable ? figures.share_refused : 0;
  }

  // Pictures that could have stayed on the card, read back: said once a pipeline for each reason,
  // with why and what keeps them there (its summary keeps the why for the Visualizers page).
  void tell_read_back(const GraphicsFigures& figures) {
    constexpr std::uint32_t kOtherCard = 1;
    constexpr std::uint32_t kNoSharing = 2;
    const std::uint32_t refused = refused_of(figures);
    if (refused == 0 || refused == told_refused_) {
      return;
    }
    told_refused_ = static_cast<std::uint8_t>(refused);
    std::string said;
    if (refused == kOtherCard) {
      const bool on_card = encode_place_ < inventory_.card_count;
      const std::uint32_t encodes = on_card ? inventory_.cards.at(encode_place_).vendor : 0;
      const bool integrated = on_card && inventory_.cards.at(encode_place_).shared_memory;
      said = std::format(
          "{} draws on the {} card and the encoder is on the {} one: its pictures are read "
          "back and copied over, which is slower (fewer a second at large sizes). Windows "
          "Settings > System > Display > Graphics: foobar2000 at {} keeps them on one card.",
          status_.visualiser, video::route::vendor_name(vendor_of(figures.drawn_card)),
          video::route::vendor_name(encodes), integrated ? "Power saving" : "High performance");
    } else if (refused == kNoSharing) {
      said = std::format(
          "{}'s graphics device cannot share its pictures: they are read back from memory, "
          "which is slower (fewer a second at large sizes).",
          status_.visualiser);
    } else {
      return;
    }
    log(LogLevel::Warning, "picture: {}", said);
    VideoBoard::instance().add_event("Picture: " + said);
  }

  void tell_steps() const {
    if (!setup_.stepped || steps_.asked == 0) {
      return;
    }
    VideoBoard::instance().add_event(
        "Picture: frames on demand - " + std::to_string(steps_.asked) + " asked for (" +
        std::to_string(steps_.ahead) +
        " while the frame before "
        "was encoded), " +
        std::to_string(steps_.came) + " drawn, " + std::to_string(steps_.waited_us / steps_.asked) +
        " us waited for each; " + std::to_string(kept_time_.stream) + " held to keep time (" +
        std::to_string(kept_time_.episodes) + " times)");
  }

  // What a frame shows: the visualizer's latest picture (`fresh`: a new one) in the layout,
  // converted for the encoder if anything changed (`changed`) - unless the rate guard holds
  // it for the stream's weight (`heavy`).
  struct FramePicture {
    bool fresh = false;
    bool changed = false;
    bool heavy = false;
  };
  [[nodiscard]] FramePicture frame_picture() {
    const Clock::time_point converting = Clock::now();
    tell_position();
    FramePicture shows;
    shows.fresh = take_latest();
    const bool wave = take_wave();
    // The layout's own changes (the elapsed time's second; its band's covers, while they move; the
    // waveform's pictures) make a new picture too.
    const bool would_change =
        refresh_times() || shows.fresh || wave || (composer_ != nullptr && composer_->moving());
    shows.changed = kept_for_weight(would_change);
    shows.heavy = would_change && !shows.changed;
    if (shows.changed) {
      shows.changed = convert_picture();
      second_.longest_convert_us = std::max(second_.longest_convert_us, micros_since(converting));
    }
    return shows;
  }

  // Encodes the frames before number `until`, each showing the visualiser's latest
  // picture, with the visualiser's clock at that frame's time.
  void make_frames(std::uint64_t until) {
    if (active_.frames == nullptr || feed_ == nullptr) {
      return;
    }
    while (frames_made_ < until) {
      apply_marks();
      // Behind: the slots whose time has passed are given up - held, not encoded - and
      // only the newest gets the latest picture.
      if (passed_over(until)) {
        hold(HoldWhy::Passed);
        continue;
      }
      choose_stride();
      if (stride_now_ > 1 && frames_made_ % stride_now_ != 0) {
        start_paced_ += start_most_ > 1 ? 1 : 0;
        hold(HoldWhy::Paced);
        continue;
      }
      if (keep_time()) {
        hold(HoldWhy::Busy);
        continue;
      }
      const Clock::time_point picture_began = Clock::now();
      const std::uint32_t asked_us = step_host();
      const FramePicture shows = frame_picture();
      note_drawing(asked_us, shows.fresh);
      const bool refresh = frames_made_ - last_encoded_ >= kRefreshFrames;
      // A keyframe by the policy's rules (keyframe_policy.h): a connection's, the schedule's
      // - every few seconds of the stream's time, however many pictures were held meanwhile
      // (the encoder counts only the pictures it is given) - a new cover's.
      if (active_.frames->take_keyframe_request()) {
        keys_.connection_asked();  // a connection started part-way, or lost frames
      }
      const bool key_due = keys_.due(frames_made_) != video::KeyframeReason::None;
      if (!shows.changed && !key_due && !refresh) {
        hold(shows.heavy ? HoldWhy::Heavy : HoldWhy::Unchanged);
        continue;
      }
      if (!encode_frame(shows, until)) {
        return;
      }
      timings_.frame.record(micros_since(picture_began));
      learn_pace(picture_began, until);
    }
  }

  // The next frame given to the encoder, showing `shows`. False if the encoder failed.
  [[nodiscard]] bool encode_frame(const FramePicture& shows, std::uint64_t until) {
    publish_live();
    const std::uint64_t number = frames_made_++;
    ++second_.frames;
    second_.catch_up += catching_up_ ? 1 : 0;
    encoded_.clear();
    // (The schedule counts from here, when it is asked for - not when the encoder gives it
    // back a few pictures later: until then every frame given asked for one again, 4
    // keyframes in a row at 2160p HEVC Better, 2 at Faster, every interval, until 0.0.92.)
    const bool key = keys_.given(number) != video::KeyframeReason::None;
    const Clock::time_point encoding = Clock::now();
    const bool new_picture = shows.fresh && shows.changed;
    if (shows.changed) {
      note_new_picture(number);
    }
    in_flight_.given(active_.stream, number, new_picture ? picture_.finished : Clock::time_point{});
    if (new_picture) {
      record_sync(number);
    }
    ask_ahead(until);
    if (!give_picture(key)) {
      fail(feed_->problem());
      return false;
    }
    last_encoded_ = number;
    if (shows.changed) {
      start_timeline::reached(start_timeline::Stage::Drawn);
    }
    const std::uint32_t encode = micros_since(encoding);
    timings_.encode.record(encode);
    second_.longest_encode_us = std::max(second_.longest_encode_us, encode);
    if (frames_file_) {
      *frames_file_ << "g," << number << ',' << encode << ',' << (key ? 1 : 0) << '\n';
    }
    keep_reference(number);
    ++encoder_fed_;
    take_encoded(encode);
    return true;
  }

  // The encoder's thread has frames (or has failed): the picture thread is to take them.
  void encoder_spoke() FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      encoder_spoke_ = true;
    }
    arrived_.notify_all();
  }

  // What has come out of the encoder since last asked: its frames delivered, the
  // hand-over of each picture it took recorded.
  void take_encoded(std::uint32_t encode_micros) {
    if (feed_ == nullptr) {
      return;
    }
    encoded_.clear();
    hand_overs_.clear();
    feed_->take(encoded_, hand_overs_);
    for (const video::HandOver& steps : hand_overs_) {
      record_hand_over(steps);
    }
    deliver(encode_micros);
    if (!failed_.load() && feed_->failed()) {
      fail(feed_->problem());
    }
  }

  // The test aid's copy of the picture just given as frame `number` (after the encode's time: its
  // cost is not the encoder's).
  void keep_reference(std::uint64_t number) {
    if (reference_ == nullptr) {
      return;
    }
    if (card_picture_ != nullptr && !readback_) {
      reference_->offer(*card_picture_, number);
    } else if (!nv12_.empty()) {
      reference_->offer(nv12_, setup_.width, setup_.height, number);
    }
  }

  // The hand-over's steps, for a picture given on the graphics card.
  void record_hand_over(const video::HandOver& steps) {
    if (card_picture_ == nullptr) {
      return;
    }
    if (frames_file_) {
      *frames_file_ << "h," << steps.wait_us << ',' << steps.give_us << ',' << steps.take_us << '\n';
    }
    timings_.encode_wrap.record(steps.wrap_us);
    timings_.encode_wait.record(steps.wait_us);
    timings_.encode_give.record(steps.give_us);
    timings_.encode_give_kcycles.record(steps.give_kcycles);
    timings_.encode_take.record(steps.take_us);
    const std::uint32_t encoder_us = steps.wait_us + steps.give_us + steps.take_us;
    timings_.encoder_time.record(encoder_us);
    ++stage_second_.encodes;
    stage_second_.encode_us += encoder_us;
  }

  // How far the stream time the new picture was drawn for is from the middle of frame
  // `number`'s time on screen (0: centered; a frame shows from n / rate to (n + 1) / rate):
  // while the clock runs steadily, for pictures drawn on this stream's clock by a
  // visualizer that asked it the time.
  void record_sync(std::uint64_t number) {
    constexpr double kMicrosPerSecond = 1e6;
    if (catching_up_ || !picture_.drawn_at || picture_.finished < stream_began_) {
      return;
    }
    const double middle = timing().middle_of(number);
    timings_.sync.record(
        video::SyncScale::biased(std::llround((*picture_.drawn_at - middle) * kMicrosPerSecond)));
  }

  // The visualizer's latest picture, if there is a new one of the size hosted: counted
  // and timed. True if it differs from the one before.
  [[nodiscard]] bool take_latest() {
    tend_resize();
    if (!host_.latest(picture_.number, picture_) || !fits_place(picture_.width, picture_.height)) {
      return false;
    }
    shared_taken_ += picture_.shared ? 1 : 0;
    if (awaited_.cx != 0 && picture_.width == awaited_.cx && picture_.height == awaited_.cy) {
      VideoBoard::instance().add_event(
          std::format("Picture: the visualizer's first picture at {}x{}, {} ms after the resize", awaited_.cx,
                      awaited_.cy, millis_since(resized_at_)));
      awaited_ = {};
    }
    if (switched_at_) {
      VideoBoard::instance().add_event(std::format("Picture: {}'s first picture {} ms after the switch",
                                                   status_.visualiser, millis_since(*switched_at_)));
      switched_at_.reset();
    }
    ++second_.pictures;
    if (!seen_picture_) {
      seen_picture_ = true;
      if (!idle_) {
        holdings::set(holdings::Part::Visualizer, holdings::State::InUse, "its first picture came");
      }
      life_stages::took(Part::FirstPicture, Way::SetUp, time_since(host_started_));
      tell_route();
      VideoBoard::instance().add_event("Picture: first picture after " +
                                       std::to_string(millis_since(began_)) + " ms");
    }
    timings_.take.record(picture_.read_micros);
    stage_sums_.take.add(picture_.read_micros);
    if (picture_.finished != Clock::time_point{}) {
      timings_.age_taken.record(micros_since(picture_.finished));
    }
    second_.longest_read_us = std::max(second_.longest_read_us, picture_.read_micros);
    const Clock::time_point arrived = Clock::now();
    if (last_picture_at_ != Clock::time_point{}) {
      const auto between = static_cast<std::uint32_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(arrived - last_picture_at_).count());
      timings_.between.record(between);
      if (!setup_.stepped) {
        timings_.draw.record(between);  // (live: its pace is all there is to see of its drawing)
        ++stage_second_.draws;
        stage_second_.draw_us += between;
      }
    }
    last_picture_at_ = arrived;
    if (resumed_at_ != Clock::time_point{}) {
      VideoBoard::instance().add_event("Picture: after idling, the first new picture " +
                                       std::to_string(millis_since(resumed_at_)) + " ms after the sound");
      resumed_at_ = {};
    }
    const bool changed = picture_.distinct != last_distinct_;
    second_.distinct += static_cast<std::uint32_t>(picture_.distinct - last_distinct_);
    last_distinct_ = picture_.distinct;
    return changed;
  }

  // The newest picture, ready for the encoder: converted on the graphics card when it
  // stayed there (card_picture_), else in memory (nv12_). False if it could not be (the
  // picture before stays).
  [[nodiscard]] bool convert_picture() {
    if (composer_ != nullptr) {
      ID3D11Texture2D* composed = composer_->compose(
          now_, picture_, wave_on_ && wave_picture_.number != 0 ? &wave_picture_ : nullptr);
      const Clock::time_point converting = Clock::now();
      ID3D11Texture2D* converted = nullptr;
      if (composed != nullptr) {
        // The visualizer's picture set into the layout by the conversion, when the
        // composer left it out.
        ID3D11Texture2D* visual = composer_->folded_visual();
        if (visual == nullptr) {
          converted = on_card_->convert(*composed);
        } else if (composer_->visual_under()) {
          converted = on_card_->convert_under(*composed, *visual);  // (the layout a layer over it)
        } else {
          converted = on_card_->convert(*composed, *visual, composer_->visualiser_origin(),
                                        composer_->visualiser_place());
        }
      }
      const std::uint32_t vp = micros_since(converting);
      const CastComposer::Timing timing = composer_->timing();
      compose_longest_.acquire_us = std::max(compose_longest_.acquire_us, timing.acquire_us);
      compose_longest_.paint_us = std::max(compose_longest_.paint_us, timing.paint_us);
      compose_longest_.end_draw_us = std::max(compose_longest_.end_draw_us, timing.end_draw_us);
      vp_longest_us_ = std::max(vp_longest_us_, vp);
      if (composed != nullptr) {
        timings_.compose_take.record(timing.acquire_us);
        timings_.compose_draw.record(timing.paint_us);
        timings_.compose_end.record(timing.end_draw_us);
        timings_.convert.record(vp);
        stage_sums_.layout.add(timing.acquire_us + timing.paint_us + timing.end_draw_us);
        stage_sums_.convert.add(vp);
        note_band_card(composer_->take_band_card());
      }
      if (converted == nullptr) {
        return false;
      }
      card_picture_ = converted;
      second_.on_card += picture_.shared ? 1 : 0;
      tap_picture();
      return true;
    }
    const Clock::time_point converting = Clock::now();
    if (picture_.shared) {
      ID3D11Texture2D* converted = on_card_ != nullptr ? on_card_->convert(*picture_.shared) : nullptr;
      if (converted == nullptr) {
        return false;
      }
      const std::uint32_t converted_us = micros_since(converting);
      timings_.convert.record(converted_us);
      stage_sums_.convert.add(converted_us);
      card_picture_ = converted;
      ++second_.on_card;
      return true;
    }
    if (depth_ == video::Depth::Ten) {
      return convert_uploaded(converting);
    }
    card_picture_ = nullptr;
    nv12_.resize(video::nv12_bytes(setup_.width, setup_.height));
    video::bgra_to_nv12(picture_.pixels, setup_.width, setup_.height, nv12_);
    moved::add(moved::Stage::Convert, nv12_.size());
    const std::uint32_t converted_us = micros_since(converting);
    timings_.convert.record(converted_us);
    stage_sums_.convert.add(converted_us);
    return true;
  }

  // 10 bits from a picture in memory (no layout, a visualizer drawing in memory): uploaded as
  // it is to the encoder's card and converted there, as a picture made there is - the
  // processor's conversion makes 8 bits only. One texture, made once.
  [[nodiscard]] bool convert_uploaded(Clock::time_point converting) {
    card_picture_ = nullptr;
    if (on_card_ == nullptr || picture_.pixels.size() < std::size_t{setup_.width} * setup_.height) {
      return false;
    }
    ID3D11Device& device = on_card_->device();
    if (uploaded_ == nullptr) {
      D3D11_TEXTURE2D_DESC description{};
      description.Width = setup_.width;
      description.Height = setup_.height;
      description.MipLevels = 1;
      description.ArraySize = 1;
      description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      description.SampleDesc.Count = 1;
      description.Usage = D3D11_USAGE_DEFAULT;
      // (Read by the converter's shaders or its video processor: as a layout's picture is made.)
      description.BindFlags =
          static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE) | static_cast<UINT>(D3D11_BIND_RENDER_TARGET);
      if (device.CreateTexture2D(&description, nullptr, uploaded_.GetAddressOf()) < 0) {
        uploaded_.Reset();
        return false;
      }
    }
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    device.GetImmediateContext(&context);
    constexpr UINT kPixelBytes = 4;
    context->UpdateSubresource(uploaded_.Get(), 0, nullptr, picture_.pixels.data(),
                               setup_.width * kPixelBytes, 0);
    moved::add(moved::Stage::Convert, picture_.pixels.size() * sizeof(std::uint32_t));
    ID3D11Texture2D* converted = on_card_->convert(*uploaded_.Get());
    if (converted == nullptr) {
      return false;
    }
    const std::uint32_t converted_us = micros_since(converting);
    timings_.convert.record(converted_us);
    stage_sums_.convert.add(converted_us);
    card_picture_ = converted;
    return true;
  }

  // The preview drawing as the cast will shows the cast's own pictures (CastTap): while one
  // of this visualizer asks, the picture just converted is shrunk on the card to the
  // preview's size - at most kTapsEvery apart. On the preview's card, the whole picture,
  // handed over there (tap_whole); elsewhere the visualizer's place, read back a picture late
  // (never waited for). Nothing is done while no preview asks.
  void tap_picture() {
    constexpr std::chrono::milliseconds kTapsEvery{33};
    constexpr double kMostWide = 1920.0;
    constexpr double kMostHigh = 1080.0;
    if (composer_ == nullptr || on_card_ == nullptr || Clock::now() - tapped_at_ < kTapsEvery) {
      return;
    }
    const std::optional<CastTap::Wanted> wanted = CastTap::instance().wanted(setup_.visualiser);
    if (!wanted || wanted->width == 0 || wanted->height == 0 || hosted_.cx <= 0 || hosted_.cy <= 0) {
      if (tap_readback_) {
        tap_readback_.reset();
        std::vector<std::uint32_t>().swap(tap_pixels_);
      }
      tap_ring_.reset();  // (and the preview's device it held)
      tap_reader_.Reset();
      return;
    }
    tapped_at_ = Clock::now();
    if (tap_whole(*wanted)) {
      return;
    }
    const POINT origin = composer_->visualiser_origin();
    const RECT area{
        .left = origin.x, .top = origin.y, .right = origin.x + hosted_.cx, .bottom = origin.y + hosted_.cy};
    // The preview's size, never larger than the place itself nor than 1080p (its shape kept).
    const double scale = std::min({1.0, static_cast<double>(hosted_.cx) / wanted->width,
                                   static_cast<double>(hosted_.cy) / wanted->height,
                                   kMostWide / wanted->width, kMostHigh / wanted->height});
    const auto width = std::max<UINT>(static_cast<UINT>(wanted->width * scale), 1);
    const auto height = std::max<UINT>(static_cast<UINT>(wanted->height * scale), 1);
    // (The whole picture, the layout a layer over it: the visualizer's alone - the preview lays its
    // own layout over it.)
    ID3D11Texture2D* shrunk = on_card_->shrink(area, width, height, composer_->visual_under());
    if (shrunk == nullptr) {
      return;
    }
    if (!tap_readback_) {
      tap_readback_.emplace(on_card_->device());
    }
    std::uint32_t read_width = 0;
    std::uint32_t read_height = 0;
    if (tap_readback_->read(*shrunk, tap_pixels_, read_width, read_height)) {
      CastTap::instance().put(tap_pixels_, read_width, read_height, ahead_seconds());
    }
  }

  // The whole picture to a preview on this card: shrunk there, never larger than the picture nor
  // than 1080p, and handed over in textures made on the preview's device (they are freed with
  // it). False if the preview's device is on another card.
  bool tap_whole(const CastTap::Wanted& wanted) {
    constexpr double kMostWide = 1920.0;
    constexpr double kMostHigh = 1080.0;
    if (wanted.reader == nullptr || wanted.picture_width == 0 || wanted.picture_height == 0) {
      return false;
    }
    if (wanted.reader != tap_reader_) {
      tap_reader_ = wanted.reader;
      tap_on_card_ = video::card_of(*tap_reader_.Get()) == video::card_of(on_card_->device());
      tap_ring_.reset();
    }
    if (!tap_on_card_) {
      return false;
    }
    if (tap_readback_) {
      tap_readback_.reset();  // (the place's bytes are not asked for now)
      std::vector<std::uint32_t>().swap(tap_pixels_);
    }
    const double scale = std::min({1.0, static_cast<double>(setup_.width) / wanted.picture_width,
                                   static_cast<double>(setup_.height) / wanted.picture_height,
                                   kMostWide / wanted.picture_width, kMostHigh / wanted.picture_height});
    const auto width = std::max<UINT>(static_cast<UINT>(wanted.picture_width * scale), 1);
    const auto height = std::max<UINT>(static_cast<UINT>(wanted.picture_height * scale), 1);
    const RECT whole{.left = 0,
                     .top = 0,
                     .right = static_cast<LONG>(setup_.width),
                     .bottom = static_cast<LONG>(setup_.height)};
    ID3D11Texture2D* shrunk = on_card_->shrink(whole, width, height);
    if (shrunk == nullptr) {
      return true;  // (not where the 3D engine converts: nothing to hand over)
    }
    if (!tap_ring_) {
      tap_ring_.emplace();
      tap_ring_->make_on(tap_reader_.Get());
    }
    if (const std::optional<video::SharedPicture> picture = tap_ring_->put(*shrunk)) {
      CastTap::instance().put_whole(*picture, ahead_seconds());
    }
    return true;
  }

  // How far ahead of what the device plays the frames being made are; negative if that is
  // not known (the device has not played yet).
  [[nodiscard]] double ahead_seconds() const {
    constexpr double kMillisecondsPerSecond = 1000.0;
    const std::uint64_t played_sound = active_.frames != nullptr ? active_.frames->played() : 0;
    if (played_sound == 0 || active_.sample_rate == 0) {
      return -1.0;
    }
    const std::uint64_t played = timing().frames_over_by(played_sound, active_.sample_rate);
    return frames_made_ > played
               ? static_cast<double>(timing().milliseconds_of(frames_made_ - played)) / kMillisecondsPerSecond
               : 0.0;
  }

  // The size the visualizer draws at, `eighths` of its place each way (even sides).
  [[nodiscard]] SIZE drawn_at(std::uint32_t eighths) const noexcept {
    return SIZE{.cx = static_cast<LONG>(video::drawn_side(static_cast<std::uint32_t>(hosted_.cx), eighths)),
                .cy = static_cast<LONG>(video::drawn_side(static_cast<std::uint32_t>(hosted_.cy), eighths))};
  }

  // Whether its size follows how it keeps up (a test aid): with the layout (whose conversion
  // scales it up into its place), from its whole size.
  [[nodiscard]] bool adapting() const noexcept {
    return composer_ != nullptr && setup_.draw_adapt != DrawAdapt::Off &&
           setup_.draw_eighths >= video::DrawScale::kWhole;
  }

  // A picture of the visualizer's that can fill its place: its size, or - with the layout,
  // which scales it up - smaller down to half each way (one drawn before a resize, or
  // after, is as good as any).
  [[nodiscard]] bool fits_place(int width, int height) const noexcept {
    if (width == hosted_.cx && height == hosted_.cy) {
      return true;
    }
    constexpr int kSlack = 2;  // (the sides are made even)
    return composer_ != nullptr && width <= hosted_.cx && height <= hosted_.cy &&
           (width * 2) + kSlack >= hosted_.cx && (height * 2) + kSlack >= hosted_.cy;
  }

  // Once a second: a visualizer that falls behind draws smaller, and larger again when it
  // keeps up (core/video/host/draw_scale.h). Judged only on seconds that say how fast it
  // draws: a stream running for a few seconds, in real time, not idle.
  void tend_draw_scale() {
    constexpr std::uint32_t kWarmSeconds = 5;
    constexpr std::uint32_t kTestSeconds = 15;
    take_retune();
    take_rate();
    streaming_seconds_ = active_.frames != nullptr ? streaming_seconds_ + 1 : 0;
    const std::uint32_t shared = std::exchange(shared_taken_, 0);
    // (A test aid: from its time on, half each way and whole in turn, 15 s each - so a
    // content's heavy stretches come at both sizes.)
    if (composer_ != nullptr && setup_.resize_test_at != 0) {
      if (streaming_seconds_ >= setup_.resize_test_at &&
          (streaming_seconds_ - setup_.resize_test_at) % kTestSeconds == 0) {
        const bool half = ((streaming_seconds_ - setup_.resize_test_at) / kTestSeconds) % 2 == 0;
        resize_to(half ? video::DrawScale::kLeast : video::DrawScale::kWhole, "a test", 0.0, second_.frames);
      }
      return;
    }
    if (!adapting()) {
      return;
    }
    // Judged on the visualizer's own drawing time (draw_scale.h's drawable): the pictures it
    // could draw a second at its size - not those shown, which the encoder's stride limits too
    // - and not at all in a second the encoder was the slower; only where its pictures come on
    // the card (what drawing smaller saves), never while a resize waits for its first picture.
    const bool judged = !idle_ && !catching_up_ && seen_picture_ && streaming_seconds_ > kWarmSeconds &&
                        host_.state() == VisualiserHost::State::Running && awaited_.cx == 0 && shared > 0;
    // (The pictures wanted: its FPS target's share of the frames - a pegged 30 is not behind.)
    const std::uint32_t wanted = second_.frames / std::max(forced_stride(), 1U);
    const std::optional<std::uint32_t> can_draw = video::drawable(stage_second_, wanted);
    const std::optional<video::DrawScale::Change> change = draw_scale_.second(
        can_draw.value_or(0), std::min(second_.new_pictures, wanted), wanted, judged && can_draw.has_value());
    if (change) {
      resize_to(change->eighths, video::draw_scale_why(change->why), change->ratio, wanted);
    }
  }

  // Once a second: an even FPS for a visualizer slower than the cast's rate (draw_rate.h) - on
  // demand, while its drawing (not the encoder) is the slower stage, and only where the size
  // cannot give way instead: Prefer Resolution, the smallest size, a pegged Render.
  void tend_draw_rate() {
    constexpr double kMicrosPerMilli = 1000.0;
    const double draw_us = stage_second_.draw_mean_us();
    const bool drawing_slower = draw_us > 0.0 && draw_us >= stage_second_.encode_mean_us();
    const bool size_cannot = setup_.draw_adapt != DrawAdapt::Eager || !adapting() ||
                             draw_scale_.eighths() <= video::DrawScale::kLeast || draw_scale_.given_up();
    const bool may =
        setup_.stepped && host_.state() == VisualiserHost::State::Running && drawing_slower && size_cannot;
    const std::uint32_t before = draw_rate_.step();
    const double frame_us = 1e6 / static_cast<double>(std::max<std::uint32_t>(setup_.frames_per_second, 1));
    const std::uint32_t step = draw_rate_.second(draw_us, frame_us, may);
    if (step == before) {
      return;
    }
    const std::uint32_t rate = setup_.frames_per_second / step;
    trace::adapt("fps_step", before, step,
                 step > before ? "the visualizer draws slower than its rate" : "it draws in time again",
                 static_cast<std::uint32_t>(draw_us), stage_second_.encode_mean_us(), second_.new_pictures);
    VideoBoard::instance().add_event(
        step == 1
            ? std::string("Picture: the visualizer draws every frame again")
            : std::format("Picture: the visualizer at a steady {} a second (its drawing takes {:.1f} ms)",
                          rate, draw_us / kMicrosPerMilli));
  }

  // What the output asked of the running picture since the last pass: the layout's text and band,
  // another visualizer.
  void take_asks() {
    take_layout();
    take_recompose();  // (first: a visualizer swapped in starts at its new place's size)
    take_switch();
  }

  // The layout changed here and now (Render > Layout, or the preview's menu, while a cast plays). In
  // place where it can be (layout_scope.h; the user, 2026-12-23: a full refresh for a slight change is
  // "wasted redundant work"): the composer running takes it, its covers, text and band kept, and only
  // what the change reaches made again - the covers beside at a new size as it comes (band_worker.h).
  // Another style or the timeline on or off: a new composer and band on the same card, the track's
  // text, band and cover given to it again (the covers kept: cover_store.h). Either way the visualizer
  // is resized where its place changed. The stream, the encoder and the visualizer go on.
  void take_recompose() FOC_EXCLUDES(mutex_) {
    layout::LayoutChoice choice;
    {
      const MutexLock lock(mutex_);
      if (!recompose_asked_) {
        return;
      }
      recompose_asked_ = false;
      choice = recompose_to_;
    }
    if (choice == setup_.layout_choice) {
      return;
    }
    const layout::LayoutChoice was = setup_.layout_choice;
    setup_.layout_choice = choice;
    if (composer_ == nullptr || layout_device_ == nullptr) {
      return;  // (no layout drawn: a picture made later takes it)
    }
    const Clock::time_point began = Clock::now();
    const SIZE before = hosted_;
    const layout::LayoutParts parts = layout::layout_parts(was, choice);
    const bool in_place = composer_->retune(was, choice);
    if (in_place) {
      const float scale = static_cast<float>(setup_.height) / video::layout::kCanvasHeight;
      hosted_ = CastComposer::visualiser_size(setup_.width, setup_.height, choice);
      if (layout_feed_ != nullptr) {
        layout_feed_->retune(choice, scale, *composer_);
      }
      // The current cover given again where its place or its size changed (its backdrop's light is
      // the band's new place's); kept on the card meanwhile.
      const UINT side = video::layout::cover_pixels(choice.shape(), scale);
      bool again = false;
      {
        const MutexLock lock(cover_->mutex);
        again = cover_->side != side || (parts & (layout::part::kShape | layout::part::kCurrent)) != 0;
        cover_->again = cover_->again || again;
        cover_->side = side;
      }
      if (again) {
        request_cover(learned_);
      }
      layout_changed_ = true;
    } else {
      layout_feed_.reset();
      {
        const life_stages::Timed timed(Part::Composer, Way::LetGo);
        composer_.reset();
      }
      start_layout(layout_device_);
      {
        const MutexLock lock(cover_->mutex);
        cover_->again = true;  // the new composer has none: the cover shown is given again
      }
      learn_track(learned_);
    }
    keys_.cover_changed(frames_made_);  // (a change as large as a new cover: a keyframe there)
    if ((hosted_.cx != before.cx || hosted_.cy != before.cy) &&
        host_.state() == VisualiserHost::State::Running) {
      SIZE wanted = hosted_;
      if (setup_.draw_budget_kpx != 0) {
        const video::DrawnSize within =
            video::drawn_within(static_cast<std::uint32_t>(hosted_.cx),
                                static_cast<std::uint32_t>(hosted_.cy), setup_.draw_budget_kpx);
        wanted = SIZE{.cx = static_cast<LONG>(within.width), .cy = static_cast<LONG>(within.height)};
      }
      resize_size(wanted, "its place in the layout changed");
    }
    if (in_place) {
      start_wave();  // (the bar's look or size may have changed: kept, resized, started or stopped)
    }
    VideoBoard::instance().add_event(
        in_place
            ? std::format("Picture: the layout changed in place in {:.1f} ms - the covers, stream, encoder "
                          "and visualizer kept",
                          std::chrono::duration<double, std::milli>(Clock::now() - began).count())
            : std::format("Picture: the layout made again in place in {:.0f} ms - the stream, encoder and "
                          "visualizer kept{}",
                          std::chrono::duration<double, std::milli>(Clock::now() - began).count(),
                          composer_ == nullptr ? " (it could not be: the visualizer alone)" : ""));
  }

  // Another visualizer, here and now (the user, 2026-12-09: a visualizer change was a new stream
  // and a new picture - a moment of silence, the TV buffering again, an encoder started again in
  // 344 ms): the old one's record kept and its host stopped, its figures started afresh, the new
  // one's drawing settings taken, and it started in the same place. The stream, the encoder, the
  // card, the layout and its covers go on.
  void take_switch() FOC_EXCLUDES(mutex_) {
    GUID visualiser{};
    {
      const MutexLock lock(mutex_);
      if (!switch_asked_) {
        return;
      }
      switch_asked_ = false;
      visualiser = switch_to_;
    }
    if (visualiser == setup_.visualiser || failed_.load()) {
      return;
    }
    const Clock::time_point began = Clock::now();
    const std::string before = status_.visualiser;
    save_summary(true);
    {
      const life_stages::Timed timed(Part::Host, Way::LetGo);
      host_.stop();
    }
    setup_.visualiser = visualiser;
    summary_ = video::VisualizerSummary{};
    summary_saved_seconds_ = 0;
    answer_watch_ = video::AnswerWatch{};
    answers_second_ = video::Answers{};
    answers_from_ = steps_.came;
    unanswered_before_ = kNoFrame;
    told_refused_ = 0;
    timings_.draw = video::StageTiming{};
    timings_.encoder_time = video::StageTiming{};
    timings_.frame = video::StageTiming{};
    awaited_ = {};
    pfc::string8 name;
    if (!ui_element::g_get_name(name, visualiser)) {
      name = "(not installed)";
    }
    status_.visualiser = name.c_str();
    status_.visualiser_id = visualiser;
    take_retune();  // its drawing settings (no host running: taken as values)
    // A new host counts its pictures from the first: taken from there (latest asks for later ones).
    picture_.number = 0;
    switched_at_ = Clock::now();
    start_visualiser();
    if (idle_) {
      host_.set_idle(true);
    }
    VideoBoard::instance().add_event(std::format(
        "Picture: {} in place of {} in {:.0f} ms - the stream, encoder and layout kept", status_.visualiser,
        before, std::chrono::duration<double, std::milli>(Clock::now() - began).count()));
  }

  // A capped quality's bitrate or quality changed (the Codec page's Apply): the guard's from
  // the next picture - the stream and the encoder go on.
  void take_rate() {
    constexpr std::uint64_t kLow = 0xFFFFFFFF;
    const std::uint64_t asked = rate_ask_.exchange(0);
    const auto kbps = static_cast<std::uint32_t>((asked >> kRateKbpsShift) & (kLow >> 1U));
    const auto quality = static_cast<std::uint32_t>(asked & kLow);
    if ((asked & kRetuneAsked) == 0 || !capped() || (kbps == setup_.kbps && quality == setup_.quality)) {
      return;
    }
    setup_.kbps = kbps;
    setup_.quality = quality;
    status_.kbps = kbps;
    bridge_rate(bridge_target_ != 0);
    VideoBoard::instance().add_event(
        std::format("Picture: retuned in place: quality {}, max {} kbit/s", quality, kbps));
  }

  // A new size limit, FPS target or way of adapting, taken while it draws (the Visualizers
  // page's Apply: no new stream - the user, 2026-12-07: "anything to save the jarring
  // restarts"). Its size follows at once: the limit's, or whole for Auto.
  void take_retune() {
    const std::uint64_t asked = retune_.exchange(0);
    if ((asked & kRetuneAsked) == 0) {
      return;
    }
    constexpr std::uint64_t kByte = 0xFF;
    setup_.draw_budget_kpx = static_cast<std::uint32_t>(asked);
    setup_.draw_fps = static_cast<std::uint8_t>((asked >> kRetuneFpsShift) & kByte);
    setup_.draw_adapt = static_cast<DrawAdapt>((asked >> kRetuneAdaptShift) & kByte);
    draw_scale_ = video::DrawScale(video::draw_scale_settings(setup_.draw_adapt != DrawAdapt::Reluctant));
    VideoBoard::instance().add_event(std::format(
        "Picture: retuned in place: size limit {} kilopixels (0: none), {} a second (0: the cast's), {}",
        setup_.draw_budget_kpx, setup_.draw_fps,
        setup_.draw_adapt == DrawAdapt::Off ? "its size kept" : "its size adapting"));
    if (composer_ == nullptr || host_.state() != VisualiserHost::State::Running || hosted_.cx <= 0) {
      return;  // (no layout, or not drawing yet: it starts at the new values)
    }
    SIZE wanted = hosted_;
    if (setup_.draw_budget_kpx != 0) {
      const video::DrawnSize within =
          video::drawn_within(static_cast<std::uint32_t>(hosted_.cx), static_cast<std::uint32_t>(hosted_.cy),
                              setup_.draw_budget_kpx);
      wanted = SIZE{.cx = static_cast<LONG>(within.width), .cy = static_cast<LONG>(within.height)};
    }
    if (wanted.cx != drawn_.cx || wanted.cy != drawn_.cy) {
      resize_size(wanted, "its Render changed");
      VideoBoard::instance().add_event(
          std::format("Picture: the visualizer draws at {}x{}: its Render changed", drawn_.cx, drawn_.cy));
    }
  }

  // Draws at `size` from now: the host resizes it, and its first picture at that size is
  // waited for (tend_resize).
  void resize_size(SIZE size, std::string_view why) {
    drawn_before_ = drawn_;
    drawn_ = size;
    host_.resize(drawn_.cx, drawn_.cy);
    if (setup_.nudge_resized) {
      host_.nudge();
    }
    awaited_ = drawn_;
    resized_at_ = Clock::now();
    nudged_at_ = resized_at_;
    status_.draw_eighths = static_cast<std::uint32_t>(drawn_.cx) * video::DrawScale::kWhole /
                           static_cast<std::uint32_t>(std::max(hosted_.cx, 1L));
    status_.drawn_width = static_cast<std::uint32_t>(drawn_.cx);
    status_.drawn_height = static_cast<std::uint32_t>(drawn_.cy);
    status_.draw_why = why;
    status_.draw_changed = resized_at_;
  }

  // Draws at `eighths` of its place from now (resize_size), told with why and how fast it drew.
  void resize_to(std::uint32_t eighths, std::string_view why, double ratio, std::uint32_t wanted) {
    resize_size(drawn_at(eighths), why);
    constexpr double kPerMille = 1000.0;
    const auto drew = static_cast<std::uint32_t>(std::lround(ratio * kPerMille));
    status_.draw_eighths = eighths;
    status_.draw_drew_permille = drew;
    trace::draw_scale(eighths, why, static_cast<std::uint32_t>(drawn_.cx),
                      static_cast<std::uint32_t>(drawn_.cy), drew);
    VideoBoard::instance().add_event(std::format(
        "Picture: the visualizer draws at {}x{} ({} of 8 each way): {}, drawing {} a second of {}", drawn_.cx,
        drawn_.cy, eighths, why, std::lround(ratio * wanted), wanted));
  }

  // While a resized visualizer's first picture at its new size has not come: its window is
  // painted again every quarter of a second (a visualizer that draws in a chain of its own
  // may have lost it in the resize), and after 10 s it goes back to the size before.
  void tend_resize() {
    constexpr std::chrono::milliseconds kNudgeEvery{250};
    constexpr std::chrono::seconds kGiveUpAfter{10};
    if (awaited_.cx == 0) {
      return;
    }
    const Clock::time_point now = Clock::now();
    if (now - resized_at_ >= kGiveUpAfter) {
      VideoBoard::instance().add_event(std::format("Picture: no picture at {}x{} in {} s: back to {}x{}",
                                                   awaited_.cx, awaited_.cy, kGiveUpAfter.count(),
                                                   drawn_before_.cx, drawn_before_.cy));
      drawn_ = drawn_before_;
      host_.resize(drawn_.cx, drawn_.cy);
      draw_scale_.refused(static_cast<std::uint32_t>(drawn_.cx) * video::DrawScale::kWhole /
                          static_cast<std::uint32_t>(std::max(hosted_.cx, 1L)));
      awaited_ = {};
      return;
    }
    if (setup_.nudge_resized && now - nudged_at_ >= kNudgeEvery) {
      nudged_at_ = now;
      host_.nudge();
    }
  }

  // No sound for a while (stopped, paused, nothing cast yet): the visualizer idles and
  // this thread sleeps, until sound comes again.
  void idle_when_quiet() {
    if (!idle_ && Clock::now() - last_sound_ >= delays::get(delays::Delay::VisualizerQuiet)) {
      idle_ = true;
      host_.set_idle(true);
      if (wave_on_) {
        wave_host_.set_idle(true);
      }
      holdings::set(holdings::Part::Visualizer, holdings::State::Kept, "no sound: it idles");
    }
  }

  // The layout around the visualizer (Setup::layout): composed on the card the picture is
  // made on, so only when there is one (`device`). The visualizer is hosted at the size of
  // its place in the layout; without the layout, at the picture's.
  void start_layout(ID3D11Device* device) {
    hosted_ = SIZE{.cx = static_cast<LONG>(setup_.width), .cy = static_cast<LONG>(setup_.height)};
    if (!setup_.layout || on_card_ == nullptr || device == nullptr) {
      return;
    }
    const life_stages::Timed timed(Part::Composer, Way::SetUp);
    // The stream's own snapshot: what made it fresh is what it draws.
    const layout::LayoutChoice& choice = setup_.layout_choice;
    composer_ = std::make_unique<CastComposer>(*device, setup_.width, setup_.height, choice);
    if (!composer_->ready()) {
      log(LogLevel::Warning, "picture: the visualizer alone ({})", composer_->problem());
      composer_.reset();
      return;
    }
    constexpr std::uint32_t kMicrosPerSecond = 1'000'000;
    composer_->set_frame_interval(kMicrosPerSecond / std::max<std::uint32_t>(setup_.frames_per_second, 1));
    hosted_ = CastComposer::visualiser_size(setup_.width, setup_.height, choice);
    {
      const MutexLock lock(cover_->mutex);
      cover_->ground = choice.layout_c();
      cover_->side = video::layout::cover_pixels(
          choice.shape(), static_cast<float>(setup_.height) / video::layout::kCanvasHeight);
    }
    if (choice.layout_c()) {
      layout_feed_ = std::make_unique<layout::LayoutFeed>(
          choice, static_cast<float>(setup_.height) / video::layout::kCanvasHeight);
    }
    // The test aid's figures over the visualizer (made anew with the composer: on its device).
    osd_ = setup_.stats_osd != 0
               ? std::make_unique<video::StatsOsd>(setup_.stats_osd ==
                                                   static_cast<std::uint8_t>(settings::StatsOverlay::Lines))
               : nullptr;
    composer_->set_overlay(osd_.get());
    // The conversion sets the visualizer's picture into the layout where it can (the 3D
    // engine converts): Direct2D then draws only the layout's own changes. Not under the figures:
    // Direct2D draws the visualizer, and them over it - unless the visualizer is the whole picture
    // and the layout a layer over it: the figures are the layer's.
    const bool fold =
        on_card_->shades(DXGI_FORMAT_B8G8R8A8_UNORM) && (osd_ == nullptr || choice.visual_whole());
    composer_->fold_visualiser(fold);
    if (fold) {
      VideoBoard::instance().add_event(choice.visual_whole()
                                           ? "Picture: the conversion lays the layout over the visualizer"
                                           : "Picture: the conversion sets the visualizer into the layout");
    }
    for (std::size_t index = 0; index < layout::kScripts.size(); ++index) {
      titleformat_compiler::get()->compile_safe(scripts_.at(index), layout::kScripts.at(index));
    }
    start_wave();
  }

  // The seek bar's waveform (Layout: Bar style, Waveform): the first waveform seekbar installed, hosted
  // live at the bar's size beside the visualizer (start_layout, and the layout made again: kept, resized
  // or stopped as it asks). None installed, or it fails: the bar is drawn, and that is said once.
  void start_wave() {
    const layout::LayoutChoice& choice = setup_.layout_choice;
    if (composer_ == nullptr || !choice.layout_c() || choice.bar_look != video::layout::BarLook::Waveform) {
      stop_wave();
      return;
    }
    const std::optional<GUID> element = visualizers::installed_waveform_bar();
    if (!element) {
      if (!std::exchange(wave_told_, true)) {
        VideoBoard::instance().add_event(
            "Seek bar: no waveform seekbar is installed (the Waveform Minibar): the bar instead");
      }
      return;
    }
    const SIZE size = CastComposer::bar_size(setup_.width, setup_.height, choice.shape());
    if (wave_on_) {
      if (size.cx != wave_size_.cx || size.cy != wave_size_.cy) {
        wave_host_.resize(size.cx, size.cy);
        wave_size_ = size;
      }
      return;
    }
    wave_host_.start(*element, size.cx, size.cy, kWavePicturesPerSecond);
    wave_on_ = true;
    wave_size_ = size;
    wave_told_ = false;
    if (learned_.is_valid()) {
      wave_host_.set_track(learned_);
    }
    wave_host_.set_position(track_seconds(), false);
    wave_host_.set_idle(idle_);
    pfc::string8 name;
    (void)ui_element::g_get_name(name, *element);
    VideoBoard::instance().add_event(std::format("Seek bar: {} at {}x{}", name.c_str(), size.cx, size.cy));
  }

  void stop_wave() {
    if (!wave_on_) {
      return;
    }
    wave_host_.stop();
    wave_on_ = false;
    wave_picture_.number = 0;
  }

  // The waveform's newest picture (true: a new one, or it went). Its host failing: the bar is drawn,
  // and why is said once.
  [[nodiscard]] bool take_wave() {
    if (!wave_on_) {
      return false;
    }
    if (wave_host_.state() == VisualiserHost::State::Failed) {
      if (!std::exchange(wave_told_, true)) {
        VideoBoard::instance().add_event(
            std::format("Seek bar: the waveform failed ({}): the bar instead", wave_host_.problem()));
      }
      return std::exchange(wave_picture_.number, 0) != 0;
    }
    return wave_host_.latest(wave_picture_.number, wave_picture_);
  }

  // What the layout shows about the track: its text (the title-formatting scripts) and
  // length now, its cover once read.
  void learn_track(const metadb_handle_ptr& track) {
    learned_ = track;
    if (composer_ == nullptr) {
      return;
    }
    now_.playing = track.is_valid();
    track_length_ = track.is_valid() ? std::max(0.0, track->get_length()) : 0.0;
    for (std::size_t index = 0; index < layout::kScripts.size(); ++index) {
      pfc::string8 text;
      if (track.is_valid() && scripts_.at(index).is_valid()) {
        track->format_title(nullptr, text, scripts_.at(index), nullptr);
      }
      now_.lines.at(index) = layout::wide(std::string_view(text.c_str(), text.length()));
    }
    now_.second = -1;  // the times are written again
    now_.total_second = -1;
    layout_changed_ = true;
    if (layout_feed_ != nullptr) {
      layout_feed_->learn(track, *composer_);
    }
    request_cover(track);
  }

  // What the layout's workers made since: the cover, and layout C's band.
  void take_layout() {
    take_cover();
    take_band();
  }

  // Layout C's band, when its worker has a new one: to the composer, and the picture drawn
  // again (a keyframe there, as for a new cover: the change is as large).
  void take_band() {
    if (layout_feed_ != nullptr && composer_ != nullptr && layout_feed_->take(*composer_)) {
      layout_changed_ = true;
      keys_.cover_changed(frames_made_);
    }
  }

  // The track's front cover, made by the cover worker. The cover shown stays until the next
  // is ready: the same one (an album's next track) is kept without a flash.
  void request_cover(const metadb_handle_ptr& track) {
    std::uint64_t generation = 0;
    {
      const MutexLock lock(cover_->mutex);
      generation = ++cover_->generation;
    }
    cover_worker_.ask(track, generation);
  }

  // A cover that has been read goes to the composer.
  void take_cover() {
    if (composer_ == nullptr) {
      return;
    }
    layout::CoverPixels cover;
    {
      const MutexLock lock(cover_->mutex);
      if (!std::exchange(cover_->ready, false) || std::exchange(cover_->same, false)) {
        return;  // (the same cover: the layout keeps the one it has)
      }
      cover = std::move(cover_->cover);
      cover_->cover = layout::CoverPixels{};
    }
    composer_->set_cover(cover);
    layout_changed_ = true;
    // The largest change of picture we cause ourselves (a new track's text alone is small;
    // the same cover, an album's next track, is no change): the frame showing it is coded
    // nearly as a keyframe anyway, so it is made one - a clean start for the decoder, and
    // the schedule counted from there. Not just after one (a stream's first cover comes a
    // moment after its first keyframe: a second one there cost ~100 KB at 2160p).
    keys_.cover_changed(frames_made_);
  }

  // How long the thread may sleep: until the clock reaches the next frame's time (then it
  // is made), at least a millisecond, at most a second (the figures are published).
  [[nodiscard]] std::chrono::milliseconds until_next_frame() const {
    constexpr std::chrono::milliseconds kShortest{1};
    if (active_.frames == nullptr) {
      return kIdleTick;
    }
    if (setup_.stepped) {
      // On at once while frames may be made - their sound come, as far as the visualizer
      // reads (stepped_until) - else until sound arrives (it wakes the thread). (Against
      // the sound's head alone it said "at once" for the last reach-worth of frames, which
      // wait for more sound: the thread spun - a whole core, 0.0.81.)
      return frames_made_ < frames_ready() ? std::chrono::milliseconds(0) : kIdleTick;
    }
    const double due = clock_.when(timing().seconds_of(frames_made_ + 1));
    const double left = due - seconds(Clock::now());
    if (!(left < std::chrono::duration<double>(kIdleTick).count())) {  // also infinity: no sound yet
      return kIdleTick;
    }
    return std::max(kShortest,
                    std::chrono::ceil<std::chrono::milliseconds>(std::chrono::duration<double>(left)));
  }

  // The elapsed time at the frame being made: where the stream started in its track,
  // plus the frame's time. True if the picture must be drawn again for it.
  [[nodiscard]] bool refresh_times() {
    if (composer_ == nullptr) {
      return false;
    }
    now_.clock = timing().seconds_of(frames_made_);  // (the stream's own: what moves in the layout)
    const bool changed =
        layout::set_times(now_, track_seconds(), track_length_) || std::exchange(layout_changed_, false);
    return changed;
  }

  // Frames that came out of the encoder (in encoded_) go to their stream. They come
  // out in the order pictures went in: the oldest picture still waiting says which
  // stream frame each is. One for a stream that has ended is not wanted any more.
  void deliver(std::uint32_t encode_micros) {
    for (video::EncodedFrame& frame : encoded_) {
      const std::optional<video::FramesInFlight::Picture> given = in_flight_.came_out();
      if (!given) {
        continue;  // a frame of the encoder's own: not ours to place
      }
      if (frame.key) {
        learn_parameters(frame);
      }
      if (given->stream != active_.stream || active_.frames == nullptr) {
        continue;
      }
      if (!first_frame_out_) {
        first_frame_out_ = true;
        life_stages::took(Part::FirstFrame, Way::SetUp, time_since(began_));
        VideoBoard::instance().add_event("Picture set up: " + stages_line(Way::SetUp));
      }
      frame.number = given->number;
      frame.finished = given->finished;
      if (guard_) {
        watch_guard(*guard_, frame);
      }
      if (given->finished != Clock::time_point{}) {
        timings_.age_encoded.record(micros_since(given->finished));
      }
      record(frame, encode_micros);
      active_.frames->push(std::move(frame));
    }
    encoded_.clear();
    announce_decided();
  }

  // The parameter sets in a keyframe: the same for every stream this encoder makes, so
  // a new stream's header can be written before its own first keyframe.
  void learn_parameters(const video::EncodedFrame& frame) FOC_EXCLUDES(mutex_) {
    found_.clear();
    video::find_parameters(codec_.load(), frame.bytes.view(), found_);
    if (!found_.complete()) {
      return;
    }
    bool first = false;
    {
      const MutexLock lock(mutex_);
      first = !parameters_.complete();
      if (parameters_ != found_) {
        parameters_ = found_;
      }
    }
    if (first) {
      VideoBoard::instance().add_event("Picture: encoder ready after " +
                                       std::to_string(millis_since(began_)) + " ms");
    }
  }

  [[nodiscard]] static long long millis_since(Clock::time_point when) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - when).count();
  }

  // Before any stream: one blank keyframe, only for its parameter sets.
  // Starts the encoder; HEVC at 10 bits that will not start gives way to 8 bits, HEVC that
  // will not start (no hardware HEVC encoder here, or one that refuses) to H.264, and the
  // streams not yet written to follow. depth_ is what started.
  bool start_encoder(video::VideoEncoder& encoder, video::VideoEncoder::Setup& encoding) {
    depth_ = encoding.depth;
    if (encoder.start(encoding)) {
      tell_depth(encoder);
      return true;
    }
    if (encoding.codec == video::Codec::Hevc && encoding.depth == video::Depth::Ten) {
      VideoBoard::instance().add_event("Picture: HEVC 10-bit would not start (" + encoder.problem() +
                                       "); 8-bit instead");
      encoding.depth = video::Depth::Eight;
      depth_ = video::Depth::Eight;
      if (encoder.start(encoding)) {
        return true;
      }
    }
    if (encoding.codec != video::Codec::Hevc) {
      return false;
    }
    VideoBoard::instance().add_event("Picture: HEVC would not start (" + encoder.problem() +
                                     "); H.264 instead");
    encoding.codec = video::Codec::H264;
    {
      const MutexLock lock(mutex_);
      codec_.store(video::Codec::H264);
      for (const Piece& piece : incoming_) {
        if (piece.frames) {
          piece.frames->set_codec(video::Codec::H264);
        }
      }
    }
    return encoder.start(encoding);
  }

  // HEVC at 10 bits started: said once, with the profile the encoder put in its output type.
  void tell_depth(const video::VideoEncoder& encoder) const {
    if (depth_ != video::Depth::Ten) {
      return;
    }
    std::string profile = "not read back";
    for (const video::SettingNote& note : encoder.settings_taken()) {
      if (note.name.starts_with("profile") && note.now) {
        profile = *note.now == 2 ? "Main10" : std::format("{}, not Main10", *note.now);
      }
    }
    VideoBoard::instance().add_event(std::format(
        "Picture: HEVC 10-bit ({}), the pictures converted to 10 bits on the graphics card", profile));
  }

  void learn_parameters_first(video::VideoEncoder& encoder) {
    in_flight_.given(0, 0);
    encoded_.clear();
    if (!encoder.encode(nv12_, true, encoded_)) {
      fail(encoder.problem());
      return;
    }
    ++encoder_fed_;
    deliver(0);
  }

  // Why a frame is held (the Video page, the seconds file and the trace count each).
  enum class HoldWhy : std::uint8_t {
    Unchanged,  // nothing new to show
    Busy,       // behind the sound, the encoder busy (keep_time)
    Late,       // too late for the device (frames_given_up)
    Heavy,      // the stream too heavy: the rate guard holds every other picture
    Passed,     // the picture's clock passed it (live)
    Paced       // between the frames that get a new picture, 1 in stride_ (pace_stride)
  };

  // A frame that changed what the device shows: the stretch without one before it.
  void note_new_picture(std::uint64_t number) {
    if (last_new_ != kNoFrame && number > last_new_) {
      second_.still_ms = std::max(second_.still_ms,
                                  static_cast<std::uint32_t>(timing().milliseconds_of(number - last_new_)));
    }
    last_new_ = number;
    ++second_.new_pictures;
  }

  // A slot that is not encoded: the frame before stays on screen. No bytes.
  void hold(HoldWhy why) {
    switch (why) {
      case HoldWhy::Unchanged:
        ++second_.held_unchanged;
        ++status_.held.unchanged;
        break;
      case HoldWhy::Busy:
        ++status_.held.busy;  // (second_.kept_time: keep_time)
        break;
      case HoldWhy::Late:
        ++second_.held_late;
        ++status_.held.late;
        break;
      case HoldWhy::Heavy:
        ++second_.held_heavy;
        ++status_.held.heavy;
        break;
      case HoldWhy::Passed:
        ++second_.held_passed;
        ++status_.held.passed;
        break;
      case HoldWhy::Paced:
        ++second_.held_paced;
        ++status_.held.paced;
        break;
    }
    if (guard_) {
      guard_->held();
    }
    ++frames_made_;
    ++second_.frames;
    ++second_.repeats;
    status_.stats.hold();
    announce_decided();
  }

  // Tells the stream's queue how far its frames are decided: up to the oldest picture
  // still inside the encoder.
  void announce_decided() {
    if (active_.frames == nullptr) {
      return;
    }
    active_.frames->decided(in_flight_.decided(active_.stream, frames_made_));
  }

  // The encoder's output, for the figures: what kind of frame it is (read from the
  // frame itself), its size, and what it cost.
  void record(const video::EncodedFrame& frame, std::uint32_t encode_micros) {
    if (const std::uint64_t played = active_.frames != nullptr ? active_.frames->played() : 0;
        played > 0 && frame.number < timing().first_frame_at(played, active_.sample_rate)) {
      ++stream_given_up_.made_late;
      ++second_given_up_.made_late;
    }
    video::FrameRecord record;
    record.kind = video::classify_frame(codec_.load(), frame.bytes.view());
    // Frames leave the encoder in the order pictures went in (B-frames 0 is asked for;
    // measured), so an HEVC B slice refers to earlier pictures only: Intel's "GPB", a P
    // frame in all but name. Counted as one.
    if (codec_.load() == video::Codec::Hevc && record.kind == video::FrameKind::Bidirectional) {
      record.kind = video::FrameKind::Predicted;
    }
    if (frame.key) {
      // Why it was asked for - or not asked for at all: the encoder's own (the schedule
      // counts from it too).
      record.reason = keys_.came_out(frame.number);
    }
    record.bytes = static_cast<std::uint32_t>(frame.bytes.size());
    record.quantiser = frame.quantiser;
    if (frame.key) {
      trace::keyframe(frame.number, video::keyframe_reason_name(record.reason), record.bytes,
                      record.quantiser, frame.number - std::min(frame.number, traced_key_));
      traced_key_ = frame.number;
    }
    record.encode_micros = encode_micros;
    record.draw_micros = picture_.read_micros;
    if (frames_file_) {
      *frames_file_ << "f," << frame.number << ',' << (frame.key ? 1 : 0) << ',' << record.bytes << ','
                    << record.quantiser << '\n';
    }
    status_.stats.add(record);
    second_.video_bytes += record.bytes;
  }

  // The last stream's end, as the pipeline stops: its frames end, the preview's tap hears the cast
  // ended, and the stream's figures are told.
  void stream_over() {
    active_.frames->end();
    CastTap::instance().cast_ended();
    life_stages::stream_ended();
    tell_frame_buffers();
    tell_stream_heap();
    tell_reads();
  }

  // How the encoded frames' ring went (since the pipeline started): blocks made, the
  // most in flight, frames that had memory of their own; and the sound's pieces. Once a
  // stream.
  void tell_frame_buffers() {
    const BufferPool<float>::Figures pieces = sound_buffers_.figures();
    VideoBoard::instance().add_event(
        std::format("Picture: sound pieces {} made, {} reused, at most {} out at once ({} kept at most); "
                    "{} let go ({} with the kept full, {} idle)",
                    pieces.made, pieces.reused, pieces.most_out, kKeptSoundPieces, pieces.let_go,
                    pieces.let_go_full, pieces.let_go_idle));
    const ByteRing::Figures ring = frame_ring_->figures();
    VideoBoard::instance().add_event(std::format(
        "Picture: frame ring {} blocks for {} frames (grown {}, made smaller {}, let go idle "
        "{}), at most {} KB "
        "in flight, {} KB now ({} KB expected); {} frames in memory of their own, {} blocks refused",
        ring.blocks, ring.pieces, ring.grown, ring.shrunk, ring.idled, ring.most_in_flight / 1024,
        ring.block / 1024, ring.expected / 1024, ring.own, ring.refused));
  }

  // The visualizer's reads against the sound it had, over the stream: a frame must not
  // be drawn before its sound has come, nor from sound already forgotten.
  void tell_reads() {
    constexpr double kBytesPerMegabyte = 1024.0 * 1024.0;
    const ClockFigures clock = host_.clock_figures();
    VideoBoard::instance().add_event(std::format(
        "Picture: the visualizer read past the sound it had {} times (by {:.1f} ms at most) and before it {} "
        "times; it reads up to {:.1f} ms past the time it is told and {:.1f} ms before it",
        clock.reads_past_end, clock.most_past_end_us / kMicrosEachMilli, clock.reads_before_start,
        clock.most_reach_us / kMicrosEachMilli, clock.most_reach_back_us / kMicrosEachMilli));
    const video::AudioWindow::Figures& window = clock.window;
    VideoBoard::instance().add_event(std::format(
        "Picture: its sound kept in {:.1f} MB at most ({} pages of {} KB had, {} let go after a calm; {} "
        "frames written over while wanted); frames given up: {} too late for the device, {} for sound "
        "written over; {} made after the device had passed them",
        static_cast<double>(window.most_pages * window.page_bytes) / kBytesPerMegabyte, window.grown,
        window.page_bytes / 1024, window.let_go, window.lost, stream_given_up_.late, stream_given_up_.gone,
        stream_given_up_.made_late));
    stream_given_up_ = {};
  }

  // What our code asked of the heap over the stream (any build): the whole way of a cast
  // - the output, the server, the picture - not only the picture test's part. With
  // record_sites (a FOC_ALLOC_SITES build) also by call stack, from 10 s in.
  void tell_stream_heap() {
    constexpr double kMegabyte = 1024.0 * 1024.0;
    const own_heap::Figures now = own_heap::figures();
    const double took = std::chrono::duration<double>(Clock::now() - stream_heap_since_).count();
    if (took >= 1.0) {
      VideoBoard::instance().add_event(
          std::format("Picture: our allocations {:.0f} a second over the stream ({:.0f} s, all our threads); "
                      "our heap {:.1f} MB "
                      "in {} blocks",
                      static_cast<double>(now.allocations - stream_heap_from_.allocations) / took, took,
                      static_cast<double>(now.bytes) / kMegabyte, now.blocks));
    }
    if (std::exchange(recording_sites_, false)) {
      std::wstring folder(MAX_PATH + 1, L'\0');
      folder.resize(GetTempPathW(static_cast<DWORD>(folder.size()), folder.data()));
      const std::filesystem::path sites =
          std::filesystem::path(folder) / L"foo_out_chromecast-alloc-sites.txt";
      if (own_heap::write_sites(sites.c_str())) {
        VideoBoard::instance().add_event("Picture: our allocations by call stack written to " +
                                         sites.string());
      }
    }
  }

  // The bitrate the encoder aims at, as set: constant and variable bitrate. By quality the
  // setting is only a ceiling (the user's 25 Mbit/s made a 33.5 MB frame ring for a stream
  // of ~3, held for the 10 minutes it remembers, 2026-12-06): 0 - nothing expected until a
  // second is measured; the ring's first block grows to what comes, half again a step.
  [[nodiscard]] std::uint32_t kbps_set() const noexcept {
    return setup_.rate_control == video::RateControl::Quality ? 0 : setup_.kbps;
  }

  // The bytes in flight for frames of `kbps`: kept for the queue's kQueuedSeconds, or the
  // device's lead if shorter (no frame is made further ahead), and a fragment being made.
  [[nodiscard]] std::size_t in_flight_for(std::uint32_t kbps) const noexcept {
    constexpr double kFragmentSeconds = 1.0;
    constexpr double kMillisecondsPerSecond = 1000.0;
    const double lead_seconds = lead_ms_.load() / kMillisecondsPerSecond;
    const auto queued = static_cast<double>(kQueuedSeconds);
    const double kept = (lead_seconds > 0.0 ? std::min(lead_seconds, queued) : queued) + kFragmentSeconds;
    return static_cast<std::size_t>(kbps * static_cast<double>(kBytesPerKilobit) * kept);
  }

  // Once a second: what the ring will have in flight - the stream's bitrate (the most of
  // its last three seconds) over the frames kept: the queue's kQueuedSeconds, or the
  // device's lead if shorter (no frame is made further ahead), and the fragment being made.
  // Nothing made lately: nothing expected, and the ring may be made smaller after a calm.
  // Then the ring made smaller after a calm even while no frames come (a picture held); a
  // block refused said at once, the first time.
  void tend_frame_ring() {
    constexpr std::size_t kRateSeconds = 3;
    std::uint32_t kbps = 0;
    for (std::size_t ago = 0; ago < kRateSeconds; ++ago) {
      kbps = std::max(kbps, status_.stats.kbps_seconds_ago(ago));
    }
    // (Before a second is measured: the bitrate set - see kbps_set.)
    frame_ring_->expect(in_flight_for(status_.stats.seconds() == 0 ? kbps_set() : kbps));
    // And what a fragment of the stream will need: the bitrate set, or what was made if more.
    if (active_.frames != nullptr) {
      active_.frames->expect_bytes_per_second(std::size_t{std::max(kbps, kbps_set())} * kBytesPerKilobit);
    }
    frame_ring_->tend();
    const ByteRing::Figures ring = frame_ring_->figures();
    if (ring.refused > ring_refused_told_) {
      if (ring_refused_told_ == 0) {
        VideoBoard::instance().add_event(std::format(
            "Picture: the frame ring's next block ({} KB) could not be had - memory short of room "
            "in one piece (32-bit); frames get memory of their own meanwhile",
            ring.refused_size / 1024));
      }
      ring_refused_told_ = ring.refused;
    }
  }

  // The second's band steps on the card (seconds file): how many were timed, each step's mean. A new
  // second's begun.
  void write_card_second() {
    *seconds_file_ << card_second_.bands;
    for (const std::uint64_t sum : card_second_.sums) {
      *seconds_file_ << ',' << (card_second_.bands == 0 ? 0 : sum / card_second_.bands);
    }
    card_second_ = CardSecond{};
  }

  // Once a second: the second's figures into the histories, the board and the trace.
  // The test aid's figures over the picture, once a second: the sound's newest second (the output's, on
  // the status board) and the picture's.
  void tell_osd(std::uint64_t waited_ms) {
    if (osd_ == nullptr) {
      return;
    }
    StatusBoard::instance().sound(osd_sound_);
    std::uint32_t references_now = 0;  // (as the encoder read it back)
    for (const video::SettingNote& note : status_.settings_taken) {
      if (note.name == "reference frames") {
        references_now = note.now.value_or(0);
      }
    }
    const bool playing = second_.ahead_ms != trace::kNotPlaying;
    osd_->set_figures(
        osd_sound_, StatusBoard::instance().delivery(),
        video::StatsOsd::Picture{
            .encoder = status_.encoder,
            .visualiser = status_.visualiser,
            .since_keyframe = status_.stats.frames_since_keyframe(),
            .height = setup_.height,
            .frames_per_second = setup_.frames_per_second,
            .target_kbps = setup_.kbps,
            .quality = setup_.quality,
            .effort = setup_.effort,
            .references = setup_.references,
            .references_now = references_now,
            .keyframe_seconds = setup_.keyframe_seconds,
            .ceiling_kbps = ceiling(),
            .guard_quantiser = status_.weight.quantiser,
            .drawn_width = status_.drawn_width,
            .drawn_height = status_.drawn_height,
            .new_pictures = second_.new_pictures,
            .wanted = target_fps(),
            .still_ms = second_.still_ms,
            .draw_us = stage_second_.draw_mean_us(),
            .take_us = stage_sums_.take.mean_us(),
            .layout_us = stage_sums_.layout.mean_us(),
            .convert_us = stage_sums_.convert.mean_us(),
            .encode_us = stage_second_.encode_mean_us(),
            .stride = status_.stride,
            .encoder_pace = second_.encoder_pace,
            .held = second_.held_late + second_.held_heavy + second_.held_passed,
            .waited_ms = static_cast<std::uint32_t>(std::min<std::uint64_t>(waited_ms, UINT32_MAX)),
            .ahead_ms = playing ? second_.ahead_ms : 0,
            .link_percent = link_steps_.carried_kbps() != 0 ? link_steps_.share_percent() : 0,
            .rate_control = setup_.rate_control,
            .hevc = status_.hevc,
            .ten_bit = status_.ten_bit,
            .hardware = status_.hardware,
            .playing = playing,
            .visual_whole = setup_.layout_choice.visual_whole(),
            .link_stride = link_stride_on_ && link_steps_.stride() > stride_steps_.stride(),
            .guard_holding = status_.weight.helping},
        status_.stats);
  }

  void publish_second() {
    constexpr std::chrono::seconds kSitesFrom{10};
    second_started_ = Clock::now();
    if (composer_ != nullptr) {
      composer_->let_go_unused(second_started_);
    }
    tend_frame_ring();
    if (setup_.record_sites && active_.stream != 0 && !recording_sites_ &&
        second_started_ - stream_heap_since_ >= kSitesFrom) {
      own_heap::record_sites(true);
      recording_sites_ = true;
    }
    video::SendFigures sent;
    if (active_.frames != nullptr) {
      sent = active_.frames->send_figures();
      status_.dropped = active_.frames->dropped();
      status_.queued = active_.frames->queued();
    }
    if (sent.audio_bytes >= last_sent_.audio_bytes) {
      status_.stats.add_audio(static_cast<std::uint32_t>(sent.audio_bytes - last_sent_.audio_bytes));
    }
    const std::uint64_t waited =
        sent.waited_ms >= last_sent_.waited_ms ? sent.waited_ms - last_sent_.waited_ms : 0;
    last_sent_ = sent;
    status_.sent = sent;
    const std::uint64_t due = frames_due();
    second_.behind_ms =
        due > frames_made_ ? static_cast<std::uint32_t>(timing().milliseconds_of(due - frames_made_)) : 0;
    note_ahead();
    note_kept_time(false);
    pace_stride();
    pace_link();
    if (last_new_ != kNoFrame && frames_made_ > last_new_) {
      second_.still_ms = std::max(
          second_.still_ms, static_cast<std::uint32_t>(timing().milliseconds_of(frames_made_ - last_new_)));
    }
    second_.waited_ms = static_cast<std::uint32_t>(sent.waited_ms);
    second_.queued = static_cast<std::uint32_t>(status_.queued);
    second_.dropped = static_cast<std::uint32_t>(status_.dropped);
    second_.fragments_without_video = static_cast<std::uint32_t>(sent.fragments_without_video);
    const ClockFigures clock = host_.clock_figures();
    second_.clock_held_back = static_cast<std::uint32_t>(clock.held_back);
    second_.clock_jumps = static_cast<std::uint32_t>(clock.jumps);
    second_.largest_clock_step_us = clock.largest_step_us;
    status_.clock = clock;
    status_.graphics = graphics_figures();
    if (seen_picture_ && status_.graphics.route != told_way_) {
      tell_route();  // the pictures come another way now: the route again
    }
    status_.on_demand = setup_.stepped;
    // The visualizer's own settings, changed in the preview: the cast's copy follows.
    if (const std::uint64_t revision = video_settings::element_settings_revision().load();
        revision != element_settings_seen_) {
      element_settings_seen_ = revision;
      host_.reload_settings();
      tell_raised_limit();
    }
    second_.presents = static_cast<std::uint32_t>(status_.graphics.presents);
    second_.taken = static_cast<std::uint32_t>(status_.graphics.captured);
    second_.unmatched = static_cast<std::uint32_t>(status_.graphics.unmatched);
    second_.shown_questions =
        static_cast<std::uint32_t>(status_.graphics.cloak_questions + status_.graphics.iconic_questions +
                                   status_.graphics.visible_questions + status_.graphics.top_questions);
    second_.answers_changed = static_cast<std::uint32_t>(status_.graphics.answers_changed);
    second_.present_failures = static_cast<std::uint32_t>(status_.graphics.present_failures);
    second_.last_failure = status_.graphics.last_failure;
    constexpr double kMillisecondsInSecond = 1000.0;
    second_.clock_reads = static_cast<std::uint32_t>(clock.reads);
    second_.clock_ms = static_cast<std::uint32_t>(std::max(clock.last_time, 0.0) * kMillisecondsInSecond);
    second_.sound_restarts = static_cast<std::uint32_t>(clock.sound_restarts);
    second_.feeds = static_cast<std::uint32_t>(clock.feeds);
    second_.sessions = clock.sessions;
    if (seconds_file_) {
      *seconds_file_ << seconds_published_ << ',' << second_.frames << ',' << second_.pictures << ','
                     << second_.distinct << ',' << second_.repeats << ',' << second_.catch_up << ','
                     << second_.behind_ms << ',' << encoder_fed_ << ',' << second_.longest_encode_us << ','
                     << clock_.speed() << ',' << frames_made_ << ',' << frames_due() << ',' << status_.queued
                     << ',' << sent.frames_written << ',' << sent.frames_left_out << ',' << clock.last_time
                     << ',' << clock.reads << ',' << clock.held_back << ',' << clock.jumps << ','
                     << clock.feeds << ',' << (status_.gpu ? 1 : 0) << ',' << second_.on_card << ','
                     << second_.longest_read_us << ',' << second_.longest_convert_us << ','
                     << status_.graphics.share_refused << ":0x" << std::hex << status_.graphics.share_result
                     << std::dec << ',' << compose_longest_.acquire_us << ',' << compose_longest_.paint_us
                     << ',' << compose_longest_.end_draw_us << ',' << vp_longest_us_ << ','
                     << status_.graphics.presents << ',' << clock.reads_past_end << ','
                     << clock.most_past_end_us / kMicrosEachMilli << ',' << clock.reads_before_start << ','
                     << clock.most_reach_us / kMicrosEachMilli << ','
                     << clock.most_reach_back_us / kMicrosEachMilli << ',' << second_given_up_.late << ','
                     << second_given_up_.gone << ',' << second_given_up_.made_late << ','
                     << clock.window.pages << ',' << clock.window.lost << ','
                     << (active_.frames != nullptr ? active_.frames->played() : 0) << ',' << second_.kept_time
                     << ',' << sent.fragments_without_video << ',' << second_.held_unchanged << ','
                     << second_.held_late << ',' << second_.held_heavy << ',' << second_.held_passed << ','
                     << second_.new_pictures << ',' << second_.still_ms << ',' << second_.held_paced << ','
                     << second_.stride << ',';
      if (second_.ahead_ms != trace::kNotPlaying) {
        *seconds_file_ << second_.ahead_ms;
      }
      *seconds_file_ << ',' << second_.encoder_pace << ',' << stage_second_.draw_mean_us() << ','
                     << stage_second_.encode_mean_us() << ',' << status_.text_reused << ','
                     << status_.shadow_scale << ',';
      write_card_second();
      *seconds_file_ << ',' << link_steps_.stride() << ',' << link_steps_.carried_kbps() << ','
                     << link_steps_.stream_kbps() << ',' << link_steps_.share_percent()
                     << '\n';  // (pace_link's)
      seconds_file_->flush();
      frames_file_->flush();  // (made with it)
      compose_longest_ = CastComposer::Timing{};
      vp_longest_us_ = 0;
    }
    status_.distinct.push(second_.distinct);
    status_.frames.push(second_.frames);
    status_.pictures.push(second_.pictures);
    status_.repeats.push(second_.repeats);
    status_.behind_ms.push(second_.behind_ms);
    status_.new_pictures.push(second_.new_pictures);
    status_.still_ms.push(second_.still_ms);
    status_.waited_ms.push(static_cast<std::uint32_t>(waited));
    status_.frames_total += second_.frames;
    status_.repeats_total += second_.repeats;
    status_.catch_up_total += second_.catch_up;
    watch_ceiling();
    tend_draw_rate();
    tend_draw_scale();
    watch_answers();
    tell_osd(waited);
    stage_second_ = {};
    stage_sums_ = {};
    if (++seconds_published_ % kRotateEverySeconds == 0) {
      status_.stats.rotate();
      timings_.age_taken.rotate();
      timings_.age_encoded.rotate();
      timings_.sync.rotate();
      if (active_.frames != nullptr) {
        active_.frames->rotate_sent_ages();
      }
      for (video::StageTiming* stage :
           {&timings_.between, &timings_.take, &timings_.compose_take, &timings_.compose_draw,
            &timings_.compose_end, &timings_.card_backdrop, &timings_.card_shadows, &timings_.card_cases,
            &timings_.card_fill, &timings_.card_text, &timings_.convert, &timings_.encode, &timings_.ask,
            &timings_.encode_wrap, &timings_.encode_wait, &timings_.encode_give,
            &timings_.encode_give_kcycles, &timings_.encode_take}) {
        stage->rotate();
      }
    }
    trace::picture_second(second_);
    // Every second - but only while a page is looking: a digest of every timing and a
    // copy of the whole record, for nobody, were a cast's steadiest waste (until 0.0.73).
    if (VideoBoard::instance().watched()) {
      report();
    }
    count_summary_second();
    second_ = trace::PictureSecond{};
    second_given_up_ = {};
  }

  void blank() { video::black_picture(depth_, setup_.width, setup_.height, nv12_); }

  Setup setup_;
  // This second's figures (trace.h). Beside setup_: each ends 4 bytes past an 8-byte boundary,
  // the two together on one (the Padding check, x64 and x86).
  trace::PictureSecond second_;
  // When a frame is a keyframe, and why (keyframe_policy.h).
  video::KeyframePolicy keys_{
      {.every = timing().frames_in(std::max<std::uint32_t>(setup_.keyframe_seconds, 1)),
       .not_within = timing().frames_in(kCoverKeyNotWithinSeconds),
       .at_cover = setup_.key_at_cover}};
  mutable Mutex mutex_;
  CondVar arrived_;
  // What the output handed over, waiting for this thread: the two lists - this and the
  // one the thread takes them into - change places, each keeping its memory.
  std::vector<Piece> incoming_ FOC_GUARDED_BY(mutex_);
  std::vector<video::HandOver> hand_overs_;  // (not guarded, this thread's: here for the 32-bit layout)
  Piece writing_ FOC_GUARDED_BY(mutex_);     // the stream the output is writing (its samples unused)
  video::VideoParameters parameters_ FOC_GUARDED_BY(mutex_);  // the encoder's, once known
  std::uint64_t streams_ FOC_GUARDED_BY(mutex_) = 0;
  std::deque<TrackMark> marks_in_ FOC_GUARDED_BY(mutex_);     // named by the output, not yet taken
  std::deque<TrackMark> marks_;                               // taken, not yet applied (this thread only)
  std::uint64_t written_ FOC_GUARDED_BY(mutex_) = 0;          // sample frames written to writing_
  GUID switch_to_ FOC_GUARDED_BY(mutex_){};                   // another visualizer asked for (switch_to)
  layout::LayoutChoice recompose_to_ FOC_GUARDED_BY(mutex_);  // another layout asked for (recompose_to)
  bool stopping_ FOC_GUARDED_BY(mutex_) = false;
  bool encoder_spoke_ FOC_GUARDED_BY(mutex_) = false;    // its thread has frames to take (encoder_spoke)
  bool switch_asked_ FOC_GUARDED_BY(mutex_) = false;     // switch_to_ waits for take_switch
  bool recompose_asked_ FOC_GUARDED_BY(mutex_) = false;  // recompose_to_ waits for take_recompose
  std::string problem_ FOC_GUARDED_BY(mutex_);
  std::atomic<bool> failed_{false};
  std::atomic<bool> resting_{false};  // see rest_at: the thread has ended
  // The codec in use: as set up, or H.264 when HEVC would not start. Changed under
  // mutex_ with the queued streams.
  std::atomic<video::Codec> codec_{setup_.codec};
  // The bits the encoder started with (start_encoder): Ten, its pictures P010. Set before the
  // encoder's thread runs, read only by it.
  video::Depth depth_ = video::Depth::Eight;
  std::atomic<std::uint32_t> lead_ms_{0};  // see set_lead (here: in the hole after the four above)
  // VideoPipeline::bridge as asked: kBridgeAsked, cover_ms above kBridgeCoverShift, within_ms below.
  static constexpr std::uint64_t kBridgeAsked = std::uint64_t{1} << 63U;
  static constexpr unsigned kBridgeCoverShift = 32;
  std::atomic<std::uint64_t> bridge_ask_{0};
  std::uint64_t bridge_target_ = 0;  // the frame the bridge's stride ends at (bridge_stride; 0: none)
  Clock::time_point bridge_began_;
  Clock::time_point bridge_until_;
  Clock::time_point streamless_since_ = Clock::now();  // this thread only
  // Its output closed then, and the keeper has it (picture_keeper.h); none: an output has.
  std::optional<Clock::time_point> orphaned_ FOC_GUARDED_BY(mutex_);
  std::uint64_t told_stream_ = 0;  // what tell_holding last said: the stream it works for,
  Clock::time_point told_until_;   // or until when it is kept

  // The thread's own:
  VisualiserHost host_;
  // The seek bar's waveform (start_wave): its host, its latest picture, its size; said why not.
  static constexpr int kWavePicturesPerSecond = 30;
  VisualiserHost wave_host_;
  HostedFrame wave_picture_;
  SIZE wave_size_{};
  bool wave_on_ = false;
  bool wave_told_ = false;
  // Zero copy: pictures left on the encoder's card are converted there; the newest such
  // picture, when it is the one to encode (else nv12_ is).
  std::unique_ptr<video::GpuNv12> on_card_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> uploaded_;  // convert_uploaded's picture
  std::optional<video::LateReadback> tap_readback_;   // (tap_picture)
  std::vector<std::uint32_t> tap_pixels_;
  std::optional<video::SharedPictureRing> tap_ring_;  // (tap_whole: its textures the preview's)
  Microsoft::WRL::ComPtr<ID3D11Device> tap_reader_;   // the preview's device it was made for
  bool tap_on_card_ = false;                          // that device is on this picture's card
  // The software encoder's: the card the picture is made on, ours (start_host), and the
  // read back of each picture from it.
  Microsoft::WRL::ComPtr<ID3D11Device> work_device_;
  std::optional<video::Nv12Readback> readback_;
  ID3D11Texture2D* card_picture_ = nullptr;
  video::EncoderFeed* feed_ = nullptr;  // the encoder's thread, while there is one (work())
  // The test aid's figures over the picture (Setup::stats_osd), drawn by the composer: made before it, so
  // that the composer goes first.
  std::unique_ptr<video::StatsOsd> osd_;
  // The layout's composer (Setup::layout; beside the other pointers for the x86 layout).
  std::unique_ptr<CastComposer> composer_;
  std::unique_ptr<layout::LayoutFeed> layout_feed_;  // layout C's text and band (with composer_)
  ID3D11Device* layout_device_ = nullptr;  // the card the layout is composed on (the encoder's or ours)
  metadb_handle_ptr learned_;              // the track the layout shows (learn_track)
  video::route::Inventory inventory_;      // what the picture could be routed over (take_route_inventory)
  std::optional<video::RateGuard> guard_;  // quality mode: the stream kept under its ceiling (rate_guard.h)
  // The layout: what it shows, and the size the visualizer is hosted at.
  layout::NowPlaying now_;
  std::array<titleformat_object::ptr, layout::kScripts.size()> scripts_;
  std::shared_ptr<CoverDrop> cover_ = std::make_shared<CoverDrop>();
  CoverWorker cover_worker_{cover_};
  double track_length_ = 0.0;
  Clock::time_point last_picture_at_;  // when the visualizer's last new picture came
  Clock::time_point last_sound_ = Clock::now();
  Clock::time_point resumed_at_;                    // sound came back after idling; no picture since
  std::chrono::milliseconds next_wait_{kIdleWait};  // until the next frame is due (until_next_frame)
  CastComposer::Timing compose_longest_;            // this second's longest, by step
  std::uint32_t vp_longest_us_ = 0;
  SIZE hosted_{};                    // the visualizer's place (its whole size)
  SIZE drawn_{};                     // the size it draws at: its place, or smaller (draw_scale_)
  SIZE drawn_before_{};              // the size before the last resize
  SIZE awaited_{};                   // a resize's size whose first picture has not come (cx 0: none)
  video::StageSecond stage_second_;  // this second's drawing and hand-overs (tend_draw_scale)
  // The other stages' times this second (the figures over the picture): taking the visualizer's
  // picture, the layout, the conversion.
  struct StageSums {
    video::StageSum take;
    video::StageSum layout;
    video::StageSum convert;
  };
  StageSums stage_sums_;
  // This second's timed bands on the card (the test aid's figures): how many, each step's sum.
  struct CardSecond {
    std::uint32_t bands = 0;
    std::array<std::uint64_t, layout::BandClock::kSteps> sums{};
  };
  CardSecond card_second_;
  Clock::time_point resized_at_;         // when it was resized last
  Clock::time_point nudged_at_;          // when its window was last painted again for it
  std::uint32_t shared_taken_ = 0;       // pictures taken on the card this second
  std::uint32_t streaming_seconds_ = 0;  // seconds a stream has been running (tend_draw_scale)
  video::DrawScale draw_scale_;
  video::DrawRate draw_rate_;                   // an even FPS where the size cannot give way (tend_draw_rate)
  video::AnswerWatch answer_watch_;             // how the visualizer answers its asks, judged (watch_answers)
  video::Answers answers_second_;               // and this second's (count_answer)
  std::uint64_t unanswered_before_ = kNoFrame;  // none in time: the newest then (count_answer)
  std::uint64_t answers_from_ = 0;              // steps_.came as this visualizer began (count_answer)
  HostedFrame picture_;                         // the visualiser's latest picture
  Clock::time_point stream_began_;              // the stream being written began (its clock from 0)
  Clock::time_point first_sound_;               // and its first sound came
  std::vector<std::byte> nv12_;                 // the same, as the encoder takes it (made when wanted)
  std::vector<video::EncodedFrame> encoded_;
  video::VideoParameters found_;    // a keyframe's parameter sets, read in (the memory kept)
  Piece active_;                    // the stream frames are being made for (its samples unused)
  std::uint64_t sound_frames_ = 0;  // of that stream's sound taken so far
  std::uint64_t frames_made_ = 0;   // for that stream
  // The elapsed time is origin_seconds_ at frame origin_frame_: where the stream starts
  // in its track, or 0 where a track begins inside it.
  std::uint64_t origin_frame_ = 0;
  double origin_seconds_ = 0.0;
  std::uint64_t encoder_fed_ = 0;                    // pictures given to the encoder, ever
  std::uint64_t traced_key_ = 0;                     // the last keyframe told to the trace
  std::uint64_t last_encoded_ = 0;                   // the last frame of that stream that was encoded
  std::unique_ptr<std::ofstream> seconds_file_;      // the test aid's figures, when asked for
  std::unique_ptr<std::ofstream> frames_file_;       // (with it, each picture's)
  std::unique_ptr<video::ReferenceCopy> reference_;  // the test aid's pictures as given, when asked for
  video::FramesInFlight in_flight_;                  // pictures inside the encoder (see frames_in_flight.h)
  video::PictureClock clock_{setup_.frames_per_second};   // see picture_clock.h
  bool seen_picture_ = false;                             // the visualizer's first picture has come
  std::uint8_t encode_place_ = video::route::kProcessor;  // where the encoder runs, in inventory_
  std::uint8_t card_place_ = video::route::kProcessor;    // the card the picture is made on, if any
  bool hardware_allowed_ = true;                          // (the test switch encoder_software: not)
  bool keep_time_on_ = true;                              // (the test switch keep_time: off)
  bool link_stride_on_ = true;                            // (the test switch link_stride: off)
  PictureRoute told_way_ = PictureRoute::None;            // how pictures came when the route was last told
  std::uint8_t told_refused_ = 0;                         // the read-back reason last told (tell_read_back)
  // The visualizer's kept settings as this pipeline's host has them (see publish_second).
  std::uint64_t element_settings_seen_ = video_settings::element_settings_revision().load();
  std::optional<video::RingMaker> ring_maker_;    // while this pipeline reads on its encoder's card
  bool first_frame_out_ = false;                  // a stream's first frame has come out of the encoder
  Clock::time_point host_started_;                // the host was told to start
  std::optional<Clock::time_point> ending_;       // the thread took its last work
  std::optional<Clock::time_point> switched_at_;  // another visualizer swapped in, its first picture awaited
  // Frames on demand: how many were asked for, how many pictures came in time, and the
  // time from each ask to its picture (or to giving up on it).
  struct Steps {
    std::uint64_t asked = 0;
    std::uint64_t ahead = 0;  // of those, while the frame before was encoded
    std::uint64_t came = 0;
    std::uint64_t waited_us = 0;
    bool answers = false;  // the last ask got its picture
  };
  Steps steps_;
  // Frames held to keep time (keep_time): over the pipeline, and in the episode under way
  // (seconds in a row that each held some).
  struct KeptTime {
    std::uint64_t stream = 0;    // held, in all
    std::uint64_t held = 0;      // held in this episode
    std::uint64_t encoded = 0;   // pictures encoded in this episode
    std::uint32_t seconds = 0;   // this episode's seconds so far
    std::uint32_t episodes = 0;  // told, in all
    bool active = false;         // an episode is under way
  };
  KeptTime kept_time_;
  video::LinkSteps link_steps_;          // (pace_link: the link's stride; kept across streams)
  std::uint64_t last_new_ = UINT64_MAX;  // the last frame that changed what the device shows (none yet)
  Clock::time_point tapped_at_;          // (tap_picture)
  // (Fourteen 4-byte members together - the stride's nine - for the x86 layout.)
  video::StrideSteps stride_steps_;    // (pace_stride)
  std::uint32_t stride_now_ = 1;       // in use: the start's or pace_stride's (choose_stride)
  std::uint32_t start_most_ = 0;       // the start's stride at its most, this stream (start_stride; 0: none)
  std::uint32_t start_paced_ = 0;      // frames held for it
  std::uint32_t bridge_most_ = 0;      // the bridge's stride at its most (bridge_stride)
  std::uint32_t bridge_kbps_ = 0;      // the bitrate followed while it lasts (bridge_rate; 0: as set)
  std::uint32_t picture_cost_us_ = 0;  // a picture's cost at the encoder's pace (learn_pace; 0: not yet)
  int gpu_priority_ = 0;               // (the test switch gpu_priority)
  static constexpr std::uint64_t kNoFrame = UINT64_MAX;
  video::VisualizerSummary summary_;         // the visualizer's cast so far (summary_now, save_summary)
  std::uint64_t ahead_frame_ = kNoFrame;     // the frame whose picture was asked for ahead
  std::uint64_t summary_saved_seconds_ = 0;  // the summary's seconds when last saved (save_summary)
  // A retune asked (retune): kRetuneAsked, the size limit in the low 32 bits, the FPS
  // target and the way of adapting above; 0: none.
  static constexpr std::uint64_t kRetuneAsked = std::uint64_t{1} << 63U;
  static constexpr unsigned kRetuneFpsShift = 32;
  static constexpr unsigned kRetuneAdaptShift = 40;
  std::atomic<std::uint64_t> retune_{0};
  static constexpr unsigned kRateKbpsShift = 32;
  std::atomic<std::uint64_t> rate_ask_{0};  // a capped quality's bitrate and quality asked for (rate)
  std::uint64_t ahead_before_ = 0;          // the newest picture's number as it was asked
  bool host_failure_told_ = false;
  bool recording_sites_ = false;  // our allocations by call stack (record_sites)
  bool catching_up_ = false;
  bool layout_changed_ = false;
  bool idle_ = false;               // no sound for a while (see idle_when_quiet); this thread only
  bool rested_orphaned_ = false;    // it came to rest while kept past its output; this thread only
  bool over_ceiling_told_ = false;  // said once (watch_ceiling)
  std::uint8_t over_ceiling_ = 0;   // seconds running over the stream's ceiling (watch_ceiling)
  // Figures, published once a second.
  VideoStatus status_;
  // Every timing's values as they are gathered (the record above has what is shown of
  // them, made when it is reported).
  struct Timings {
    video::StageTiming between;
    video::StageTiming take;
    video::StageTiming compose_take;
    video::StageTiming compose_draw;
    video::StageTiming compose_end;
    video::StageTiming card_backdrop;
    video::StageTiming card_shadows;
    video::StageTiming card_cases;
    video::StageTiming card_fill;
    video::StageTiming card_text;
    video::StageTiming convert;
    video::StageTiming readback;
    video::StageTiming encode;
    video::StageTiming ask;
    video::StageTiming encode_wrap;
    video::StageTiming encode_wait;
    video::StageTiming encode_give;
    video::StageTiming encode_give_kcycles;
    video::StageTiming encode_take;
    // Per frame, for the Visualizers page: the visualizer's own drawing (on demand: the ask to
    // its picture, less our taking it; live: between its pictures), the encoder's time (waiting
    // to be asked, giving, taking), the whole frame (the ask to the encoder having it).
    video::StageTiming draw;
    video::StageTiming encoder_time;
    video::StageTiming frame;
    video::LatencyTiming age_taken;
    video::LatencyTiming age_encoded;
    video::SyncTiming sync;
  };
  Timings timings_;
  // Frames given up (frames_given_up), over the stream and this second.
  struct GivenUpCounts {
    std::uint64_t late = 0;
    std::uint64_t gone = 0;
    std::uint64_t made_late = 0;  // made (drawn and encoded) after the device had passed them: wasted
  };
  GivenUpCounts stream_given_up_;
  GivenUpCounts second_given_up_;
  Clock::time_point second_started_ = Clock::now();
  Clock::time_point live_published_;        // when the live figures were last published (publish_live)
  Clock::time_point began_ = Clock::now();  // when the pipeline was made
  video::SendFigures last_sent_;            // the active stream's figures at the last publish
  std::uint64_t last_distinct_ = 0;
  std::uint64_t seconds_published_ = 0;
  SoundNow osd_sound_;  // (tell_osd: kept, its words reused)
  // (Below: the pools, kept apart from the members above for the x86 layout.)
  // The pieces' sound buffers, kept between them: one or two in use, the rest of a burst
  // (the thread held up) let go when they are not taken again.
  // Sound pieces (sound()): half a second of the stream's sound each - 172 KB at 44.1 kHz
  // stereo, 750 KB at 192 kHz - eight kept for a skip's rush of sound; one left unused
  // through 256 others taken goes.
  static constexpr std::size_t kMostKeptSound =
      std::size_t{192000};  // floats: half a second of 192 kHz stereo
  // After a skip foobar2000's output buffer of sound arrives at once, faster than the
  // thread takes it while the encoder starts: 24 pieces out at once with a 3 s lead
  // (measured 2026-12-04; 8 kept made 4-5 new pieces a skip, given back again). Kept: as
  // many as come back, up to 64 and 16 MB (8 MB in a 32-bit process) - one left unused
  // through 256 takes goes.
  static constexpr std::size_t kKeptSoundPieces = 64;
  static constexpr std::size_t kKeptSoundBytes =
      sizeof(void*) == 4 ? std::size_t{8} << 20U : std::size_t{16} << 20U;
  BufferPool<float> sound_buffers_{{.spares = kKeptSoundPieces,
                                    .largest = kMostKeptSound,
                                    .most_bytes = kKeptSoundBytes,
                                    .idle_takes = 256}};
  // The encoded frames, one after another from the encoder to the fragment they are
  // copied into (see ByteRing): what is in flight is about a fragment - a second - of
  // the stream, up to the queue's kQueuedSeconds when the sending falls behind. Starts
  // at 256 KB (a still picture's second at 2160p); made smaller after 10 s under a
  // quarter (a minute while frames flow: the picture filling the screen starts small, and
  // a block shrunk then is grown again three times - measured 2026-12-04); never past 64 MB
  // (16 MB in a 32-bit process: room in one piece is scarcer there) - a frame past that
  // gets memory of its own, as every one did before.
  static constexpr std::size_t kFirstRingBytes = std::size_t{256} << 10U;
  static constexpr std::size_t kMostRingBytes =
      sizeof(void*) == 4 ? std::size_t{16} << 20U : std::size_t{64} << 20U;
  static constexpr std::chrono::seconds kRingCalm{10};
  static constexpr std::chrono::seconds kRingCalmFlowing{60};
  // Made smaller only after this long under a quarter of the block: a cast's bitrate swings
  // with what it shows, and a block shrunk after one quiet minute was grown again when the
  // picture got busy - 33.5 MB made again, its pages first-touched (~500 faults a second
  // for 10-15 s; a trace of the user's cast, 2026-12-06).
  static constexpr std::chrono::minutes kRingRemember{10};
  std::shared_ptr<ByteRing> frame_ring_ = std::make_shared<ByteRing>(
      ByteRing::Limits{.first = kFirstRingBytes,
                       .most = kMostRingBytes,
                       .places = static_cast<std::size_t>(timing().frames_in(kQueuedSeconds + 2)),
                       .calm = kRingCalm,
                       .calm_flowing = kRingCalmFlowing,
                       .remember = kRingRemember,
                       .told = &trace_frame_ring});
  std::uint64_t ring_refused_told_ = 0;
  own_heap::Figures stream_heap_from_;  // as the stream began
  Clock::time_point stream_heap_since_ = Clock::now();
  std::thread thread_;  // last: it uses everything above
};

namespace {

// How a visualizer's size follows how it keeps up, from the picture's format (its Render Auto,
// its FPS target, Prefer): not at all; eagerly (its FPS kept, or pegged); or reluctantly.
VideoPipeline::DrawAdapt draw_adapt_of(const settings::PictureFormat& format) {
  if (!format.draw_smaller) {
    return VideoPipeline::DrawAdapt::Off;
  }
  return format.prefer_fps || format.draw_fps != 0 ? VideoPipeline::DrawAdapt::Eager
                                                   : VideoPipeline::DrawAdapt::Reluctant;
}

}  // namespace

VideoPipeline::Setup VideoPipeline::from(const GUID& visualiser, const settings::PictureFormat& format) {
  constexpr std::int64_t kHourSeconds = 3600;
  video::RateControl rate = video::RateControl::ConstantBitrate;
  if (format.rate == settings::PictureRate::Variable) {
    rate = video::RateControl::VariableBitrate;
  } else if (format.rate == settings::PictureRate::Quality) {
    rate = video::RateControl::Quality;
  } else if (format.rate == settings::PictureRate::CappedQuality) {
    rate = video::RateControl::CappedQuality;
  }
  return Setup{
      .visualiser = visualiser,
      .width = format.width,
      .height = format.height,
      .frames_per_second = format.frames_per_second,
      .kbps = format.kbps,
      // A test aid (unlisted): each second's figures to the seconds file in a cast too.
      .write_seconds =
          fb2k::configStore::get()->getConfigInt("foo_out_chromecast.video.seconds_file", 0) != 0,
      .record_sites = fb2k::configStore::get()->getConfigInt("foo_out_chromecast.video.alloc_sites", 0) != 0,
      .late_rule = static_cast<Setup::LateRule>(std::clamp<std::int64_t>(
          fb2k::configStore::get()->getConfigInt("foo_out_chromecast.video.late_rule", 0), 0, 2)),
      .stepped = settings::picture_on_demand(),
      .zero_copy = format.zero_copy,
      .layout = format.layout,
      .key_at_cover = format.key_at_cover,
      .draw_adapt = draw_adapt_of(format),
      .draw_eighths = format.draw_eighths,
      .draw_budget_kpx = format.draw_budget_kpx,
      .resize_test_at = static_cast<std::uint32_t>(std::clamp<std::int64_t>(
          fb2k::configStore::get()->getConfigInt("foo_out_chromecast.video.draw_resize_at", 0), 0,
          kHourSeconds)),
      .nudge_resized = fb2k::configStore::get()->getConfigInt("foo_out_chromecast.video.draw_nudge", 1) != 0,
      .codec = format.hevc ? video::Codec::Hevc : video::Codec::H264,
      .depth = format.hevc && format.ten_bit ? video::Depth::Ten : video::Depth::Eight,
      .rate_control = rate,
      .draw_fps = static_cast<std::uint8_t>(std::min<std::uint32_t>(format.draw_fps, UINT8_MAX)),
      .reference_every = static_cast<std::uint8_t>(std::clamp<std::int64_t>(
          fb2k::configStore::get()->getConfigInt("foo_out_chromecast.video.reference_every", 0), 0,
          UINT8_MAX)),
      .stats_osd = static_cast<std::uint8_t>(format.stats_overlay),
      .quality = format.quality,
      .effort = settings::effort_of(format.speed),
      .keyframe_seconds = format.keyframe_seconds,
      .references = format.references,
      .level = format.level,
      .ceiling_kbps = format.ceiling_kbps,
      .layout_choice = format.layout_choice};
}

VideoPipeline::VideoPipeline(const Setup& setup) : worker_(std::make_shared<Worker>(setup)) {}
VideoPipeline::~VideoPipeline() = default;

std::shared_ptr<video::VideoFrames> VideoPipeline::begin_stream(std::uint32_t sample_rate,
                                                                std::uint32_t channels,
                                                                double start_seconds) {
  return worker_->begin_stream(sample_rate, channels, start_seconds);
}
void VideoPipeline::sound(std::span<const audio_sample> interleaved) {
  worker_->sound(interleaved);
}
void VideoPipeline::end_streams() {
  worker_->end_streams();
}
void VideoPipeline::set_track(const metadb_handle_ptr& track) {
  worker_->set_track(track);
}
void VideoPipeline::set_lead(std::uint32_t lead_ms) {
  worker_->set_lead(lead_ms);
}
void VideoPipeline::bridge(std::uint32_t cover_ms, std::uint32_t within_ms) {
  worker_->bridge(cover_ms, within_ms);
}
void VideoPipeline::retune(const settings::PictureFormat& format) {
  worker_->retune(format.draw_budget_kpx, static_cast<std::uint8_t>(format.draw_fps), draw_adapt_of(format));
  worker_->rate(format.kbps, format.quality);
}

void VideoPipeline::recompose(const settings::PictureFormat& format) {
  worker_->recompose_to(format.layout_choice);
}

void VideoPipeline::switch_visualiser(const GUID& visualiser, const settings::PictureFormat& format) {
  worker_->switch_to(visualiser, format.draw_budget_kpx, static_cast<std::uint8_t>(format.draw_fps),
                     draw_adapt_of(format));
}
bool VideoPipeline::resting() const {
  return worker_->resting();
}
void VideoPipeline::orphan() noexcept {
  worker_->orphan(true);
}
void VideoPipeline::adopt() noexcept {
  worker_->orphan(false);
}
void VideoPipeline::nudge() noexcept {
  worker_->nudge();
}

bool VideoPipeline::failed() const {
  return worker_->failed();
}
std::string VideoPipeline::problem() const {
  return worker_->problem();
}

}  // namespace foc
