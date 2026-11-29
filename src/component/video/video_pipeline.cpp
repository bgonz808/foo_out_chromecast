#include "video_pipeline.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "copy_graphics.h"
#include "core/attributes.h"
#include "core/log.h"
#include "core/sync.h"
#include "core/timing/start_timeline.h"
#include "core/trace.h"
#include "core/video/encode/frame_kind.h"
#include "core/video/encode/h264_encoder.h"
#include "core/video/encode/nv12.h"
#include "core/video/package/fmp4.h"
#include "core/video/stream/video_frames.h"
#include "video_board.h"
#include "vis_host.h"

namespace foc {
namespace {

// How long the thread sleeps when it has nothing to do: short enough that a frame
// is never late by much, long enough to cost nothing.
constexpr std::chrono::milliseconds kIdleWait{4};
// The output is given its sound in bursts (a quarter of a second at a time, say), so
// the sound's head moves in steps. Frames are made at a steady pace instead, this far
// behind the head: far enough that the next burst has always arrived.
constexpr double kHoldBackSeconds = 0.5;
// How the clock follows the sound, by kind of start.
struct Following {
  double comfort;   // up to this far behind the arrived sound, exactly real time
  double catch_up;  // further behind than this, it jumps
  double fastest;   // in between, at most this much faster than real time
};
// The first stream of a cast: the device plays almost as soon as data arrives, so the
// picture stays close behind the sound (the device waits for both).
constexpr Following kStarting{.comfort = 0.5, .catch_up = 1.5, .fastest = 1.1};
// A stream that follows another (the next song): its sound arrives in a burst (the
// output's buffer is filled faster than real time), but the device plays it only once
// the song before has ended, seconds later. So the picture may trail the burst; no
// jumping, no running fast (that made the first 10 s of every song stutter); 2%
// faster is not visible.
constexpr Following kFollowing{.comfort = 3.0, .catch_up = 6.0, .fastest = 1.02};
// How strongly the pace is pulled back into range.
constexpr double kPull = 0.1;
constexpr double kSlowest = 0.9;
// Frames a stream's queue keeps when nobody is taking them.
constexpr std::size_t kQueuedSeconds = 8;
constexpr std::uint32_t kMiddleEffort = 50;
constexpr std::uint32_t kKeyframeSeconds = 2;
// Figures are published this often; the histograms start a new generation every
// few minutes, so that they show what it has been like lately.
constexpr std::chrono::seconds kPublishEvery{1};
// A picture that did not change is not encoded again - the frame before it stays on
// screen - except this often, so that every fragment of the stream carries one.
constexpr std::uint64_t kRefreshFrames = 30;
constexpr std::uint64_t kRotateEverySeconds = 300;
using Clock = std::chrono::steady_clock;

std::uint32_t micros_since(Clock::time_point start) noexcept {
  return static_cast<std::uint32_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
}

// "No picture" in NV12: black.
constexpr std::byte kBlackLuma{16};
constexpr std::byte kNoColour{128};

// A piece of what the output handed over, in order: sound for one stream, or the
// start or end of a stream.
struct Piece {
  std::uint64_t stream = 0;  // 0: no stream is being written any more
  std::shared_ptr<video::VideoFrames> frames;
  std::uint32_t sample_rate = 0;
  std::uint32_t channels = 0;
  std::vector<float> samples;
};

}  // namespace

class VideoPipeline::Worker {
 public:
  explicit Worker(const Setup& setup)
      : setup_(setup), nv12_(video::nv12_bytes(setup.width, setup.height)), thread_([this] { run(); }) {}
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

  [[nodiscard]] std::shared_ptr<video::VideoFrames> begin_stream(std::uint32_t sample_rate,
                                                                 std::uint32_t channels)
      FOC_EXCLUDES(mutex_) {
    auto frames = std::make_shared<video::VideoFrames>(
        setup_.width, setup_.height, setup_.frames_per_second,
        static_cast<std::size_t>(setup_.frames_per_second) * kQueuedSeconds);
    {
      const MutexLock lock(mutex_);
      frames->seed_parameters(parameters_);
      writing_ = Piece{.stream = ++streams_,
                       .frames = frames,
                       .sample_rate = sample_rate,
                       .channels = channels,
                       .samples = {}};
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
    if (incoming_.empty() || incoming_.back().stream != writing_.stream) {
      incoming_.push_back(writing_);
    }
    std::vector<float>& samples = incoming_.back().samples;
    samples.reserve(samples.size() + interleaved.size());
    for (const audio_sample sample : interleaved) {
      samples.push_back(static_cast<float>(sample));
    }
  }

  void end_streams() FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      writing_ = Piece{};
      incoming_.clear();  // what was on its way is not wanted any more
      incoming_.push_back(Piece{});
    }
    arrived_.notify_all();
  }

  void set_track(const metadb_handle_ptr& track) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    track_ = track;
    track_changed_ = true;
  }

  [[nodiscard]] bool failed() const noexcept { return failed_.load(); }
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
    VideoBoard::instance().publish(status_);
    if (active_.frames != nullptr) {
      active_.frames->end();  // whoever sends the stream stops waiting for frames
    }
  }

  void run() {
    try {
      work();
    } catch (const std::exception& error) {
      fail(std::string("The picture stopped: ") + error.what());
    }
    host_.stop();
    if (!failed_.load()) {
      status_.state = "stopped";
      VideoBoard::instance().publish(status_);
    }
  }

  void work() {
    video::H264Encoder encoder;
    video::H264Encoder::Setup encoding;
    encoding.width = setup_.width;
    encoding.height = setup_.height;
    encoding.frames_per_second = setup_.frames_per_second;
    encoding.settings.kbps = setup_.kbps;
    encoding.settings.effort = kMiddleEffort;
    encoding.settings.keyframe_seconds = kKeyframeSeconds;
    // Each frame out as soon as it is made: a picture that changes rarely must not
    // wait inside the encoder for the next one.
    encoding.settings.low_latency = true;
    pfc::string8 visualiser;
    if (!ui_element::g_get_name(visualiser, setup_.visualiser)) {
      visualiser = "(not installed)";
    }
    status_.visualiser = visualiser.c_str();
    status_.width = setup_.width;
    status_.height = setup_.height;
    status_.frames_per_second = setup_.frames_per_second;
    status_.kbps = setup_.kbps;
    status_.stats = video::VideoStats(setup_.frames_per_second, setup_.width, setup_.height);
    status_.state = "starting";
    if (!encoder.start(encoding)) {
      fail(encoder.problem());
    } else {
      log(LogLevel::Info, "picture: {}x{} at {} frames a second, {} kbit/s, encoder \"{}\" ({})",
          setup_.width, setup_.height, setup_.frames_per_second, setup_.kbps, encoder.name(),
          encoder.hardware() ? "hardware" : "software");
      status_.encoder = encoder.name();
      status_.hardware = encoder.hardware();
      status_.state = "running";
      trace::picture_start(status_.visualiser, encoder.name(), encoder.hardware(), setup_.width,
                           setup_.height, setup_.frames_per_second, setup_.kbps);
      VideoBoard::instance().add_event("Picture started: " + status_.visualiser + ", " + encoder.name());
    }
    VideoBoard::instance().publish(status_);
    second_started_ = Clock::now();
    blank();
    if (!failed_.load()) {
      learn_parameters_first(encoder);
    }
    host_.start(setup_.visualiser, static_cast<int>(setup_.width), static_cast<int>(setup_.height),
                static_cast<int>(setup_.frames_per_second));

    std::deque<Piece> taken;
    for (;;) {
      metadb_handle_ptr track;
      bool new_track = false;
      {
        MutexLock lock(mutex_);
        if (incoming_.empty() && !stopping_) {
          (void)arrived_.wait_for(lock, kIdleWait);
        }
        if (stopping_) {
          break;
        }
        taken.swap(incoming_);
        new_track = std::exchange(track_changed_, false);
        track = track_;
      }
      if (new_track) {
        host_.set_track(track);
      }
      for (Piece& piece : taken) {
        take(piece, encoder);
      }
      taken.clear();
      if (!failed_.load()) {
        make_frames(encoder, frames_allowed());
        encoded_.clear();
        encoder.collect(encoded_);
        deliver(0);
      }
      if (!host_failure_told_ && host_.state() == VisualiserHost::State::Failed) {
        host_failure_told_ = true;
        fail(host_.problem());
      }
      if (Clock::now() - second_started_ >= kPublishEvery) {
        publish_second();
      }
    }
    if (active_.frames != nullptr) {
      active_.frames->end();
    }
  }

  // One piece of what the output handed over.
  void take(Piece& piece, video::H264Encoder& encoder) {
    if (piece.stream != active_.stream) {
      // Another stream starts (or none): the one before gets the frames still due
      // to it, and is closed.
      if (active_.frames != nullptr) {
        if (!failed_.load()) {
          make_frames(encoder, frames_due());
        }
        active_.frames->end();
        trace::picture_stream(active_.stream, false);
      }
      if (piece.stream != 0) {
        trace::picture_stream(piece.stream, true);
        ++status_.streams;
      }
      last_sent_ = video::SendFigures{};
      follows_song_ = active_.stream != 0 && piece.stream != 0;
      active_ = Piece{.stream = piece.stream,
                      .frames = piece.frames,
                      .sample_rate = piece.sample_rate,
                      .channels = piece.channels,
                      .samples = {}};
      sound_frames_ = 0;
      frames_made_ = 0;
      last_encoded_ = 0;
      last_key_ = 0;
      key_wanted_ = true;
      clock_anchor_ = Clock::now();
      clock_position_ = 0.0;
      clock_speed_ = 1.0;
      host_.restart_clock(0.0);
      if (failed_.load() && active_.frames != nullptr) {
        active_.frames->end();
      }
    }
    if (piece.samples.empty() || active_.channels == 0 || active_.sample_rate == 0) {
      return;
    }
    host_.feed(piece.samples, active_.sample_rate, active_.channels,
               static_cast<double>(sound_frames_) / active_.sample_rate);
    sound_frames_ += piece.samples.size() / active_.channels;
  }

  // The frame number the sound's head has reached in the stream being written.
  [[nodiscard]] std::uint64_t frames_due() const noexcept {
    return active_.sample_rate == 0 ? 0 : (sound_frames_ * setup_.frames_per_second) / active_.sample_rate;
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
    const auto now = Clock::now();
    const double rate = setup_.frames_per_second;
    const double head = static_cast<double>(frames_due()) / rate;
    double position = video_clock(now);
    const double behind = head - position;
    const Following& follow = follows_song_ ? kFollowing : kStarting;
    catching_up_ = behind > follow.catch_up;
    if (catching_up_) {
      position = head - kHoldBackSeconds;
      anchor(now, position, 1.0);
    } else {
      double speed = 1.0;
      if (behind < kHoldBackSeconds) {
        speed = std::clamp(1.0 + (kPull * (behind - kHoldBackSeconds)), kSlowest, 1.0);
      } else if (behind > follow.comfort) {
        speed = std::clamp(1.0 + (kPull * (behind - follow.comfort)), 1.0, follow.fastest);
      }
      constexpr double kSpeedStep = 0.005;  // smaller changes are not worth a new anchor
      if (std::abs(speed - clock_speed_) >= kSpeedStep) {
        anchor(now, position, speed);
      }
    }
    const auto reached = static_cast<std::uint64_t>(std::max(position, 0.0) * rate);
    return std::min(frames_due(), std::max(reached, frames_made_));
  }

  // The picture's clock at `now`.
  [[nodiscard]] double video_clock(Clock::time_point now) const {
    return clock_position_ + (std::chrono::duration<double>(now - clock_anchor_).count() * clock_speed_);
  }

  // The clock continues from `position` at `speed`; the visualiser's with it.
  void anchor(Clock::time_point now, double position, double speed) {
    clock_anchor_ = now;
    clock_position_ = position;
    clock_speed_ = speed;
    host_.set_clock(position, speed);
  }

  // Encodes the frames before number `until`, each showing the visualiser's latest
  // picture, with the visualiser's clock at that frame's time.
  void make_frames(video::H264Encoder& encoder, std::uint64_t until) {
    if (active_.frames == nullptr) {
      return;
    }
    while (frames_made_ < until) {
      // Behind: the slots whose time has passed are given up - held, not encoded - and
      // only the newest gets the latest picture.
      if (frames_made_ + 1 < until) {
        hold();
        continue;
      }
      const Clock::time_point converting = Clock::now();
      bool changed = false;
      if (host_.latest(picture_.number, picture_) && std::cmp_equal(picture_.width, setup_.width) &&
          std::cmp_equal(picture_.height, setup_.height)) {
        ++second_.pictures;
        if (!seen_picture_) {
          seen_picture_ = true;
          VideoBoard::instance().add_event("Picture: first picture after " +
                                           std::to_string(millis_since(began_)) + " ms");
        }
        status_.read_micros.record(picture_.read_micros);
        second_.longest_read_us = std::max(second_.longest_read_us, picture_.read_micros);
        changed = picture_.distinct != last_distinct_;
        second_.distinct += static_cast<std::uint32_t>(picture_.distinct - last_distinct_);
        last_distinct_ = picture_.distinct;
        if (changed) {
          video::bgra_to_nv12(picture_.pixels, setup_.width, setup_.height, nv12_);
          const std::uint32_t convert = micros_since(converting);
          status_.convert_micros.record(convert);
          second_.longest_convert_us = std::max(second_.longest_convert_us, convert);
        }
      }
      const bool refresh = frames_made_ - last_encoded_ >= kRefreshFrames;
      // A keyframe every few seconds of the stream's time, however many pictures were
      // held meanwhile (the encoder counts only the pictures it is given).
      const std::uint64_t key_every = static_cast<std::uint64_t>(kKeyframeSeconds) * setup_.frames_per_second;
      key_wanted_ =
          key_wanted_ || frames_made_ - last_key_ >= key_every || active_.frames->take_keyframe_request();
      if (!changed && !key_wanted_ && !refresh) {
        hold();
        continue;
      }
      const std::uint64_t number = frames_made_++;
      ++second_.frames;
      second_.catch_up += catching_up_ ? 1 : 0;
      encoded_.clear();
      const bool key = std::exchange(key_wanted_, false);
      const Clock::time_point encoding = Clock::now();
      pending_.push_back(Pending{.stream = active_.stream, .number = number});
      if (!encoder.encode(nv12_, key, encoded_)) {
        fail(encoder.problem());
        return;
      }
      last_encoded_ = number;
      if (changed) {
        start_timeline::reached(start_timeline::Stage::Drawn);
      }
      const std::uint32_t encode = micros_since(encoding);
      second_.longest_encode_us = std::max(second_.longest_encode_us, encode);
      ++encoder_fed_;
      deliver(encode);
    }
  }

  // Frames that came out of the encoder (in encoded_) go to their stream. They come
  // out in the order pictures went in: the oldest picture still waiting says which
  // stream frame each is. One for a stream that has ended is not wanted any more.
  void deliver(std::uint32_t encode_micros) {
    for (video::EncodedFrame& frame : encoded_) {
      if (pending_.empty()) {
        continue;
      }
      const Pending given = pending_.front();
      pending_.pop_front();
      if (frame.key) {
        learn_parameters(frame);
      }
      if (given.stream != active_.stream || active_.frames == nullptr) {
        continue;
      }
      frame.number = given.number;
      if (frame.key) {
        last_key_ = frame.number;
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
    std::vector<std::byte> unused;
    video::H264Parameters found;
    (void)video::h264_frame_for_mp4(frame.bytes, unused, &found);
    if (!found.complete()) {
      return;
    }
    bool first = false;
    {
      const MutexLock lock(mutex_);
      first = !parameters_.complete();
      parameters_ = std::move(found);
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
  void learn_parameters_first(video::H264Encoder& encoder) {
    pending_.push_back(Pending{.stream = 0, .number = 0});
    encoded_.clear();
    if (!encoder.encode(nv12_, true, encoded_)) {
      fail(encoder.problem());
      return;
    }
    ++encoder_fed_;
    deliver(0);
  }

  // A slot that is not encoded: the frame before stays on screen. No bytes.
  void hold() {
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
    std::uint64_t through = frames_made_;
    for (const Pending& waiting : pending_) {
      if (waiting.stream == active_.stream) {
        through = std::min(through, waiting.number);
        break;
      }
    }
    active_.frames->decided(through);
  }

  // The encoder's output, for the figures: what kind of frame it is (read from the
  // frame itself), its size, and what it cost.
  void record(const video::EncodedFrame& frame, std::uint32_t encode_micros) {
    video::FrameRecord record;
    record.kind = video::classify_frame(video::Codec::H264, frame.bytes);
    if (frame.key) {
      record.reason = frame.number == 0 ? video::KeyframeReason::Start : video::KeyframeReason::Interval;
    }
    record.bytes = static_cast<std::uint32_t>(frame.bytes.size());
    record.quantiser = frame.quantiser;
    record.encode_micros = encode_micros;
    record.draw_micros = picture_.read_micros;
    status_.stats.add(record);
    second_.video_bytes += record.bytes;
  }

  // Once a second: the second's figures into the histories, the board and the trace.
  void publish_second() {
    constexpr std::uint32_t kMillisecondsPerSecond = 1000;
    second_started_ = Clock::now();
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
    second_.behind_ms = due > frames_made_
                            ? static_cast<std::uint32_t>(((due - frames_made_) * kMillisecondsPerSecond) /
                                                         setup_.frames_per_second)
                            : 0;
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
    status_.distinct.push(second_.distinct);
    status_.frames.push(second_.frames);
    status_.pictures.push(second_.pictures);
    status_.repeats.push(second_.repeats);
    status_.behind_ms.push(second_.behind_ms);
    status_.waited_ms.push(static_cast<std::uint32_t>(waited));
    status_.frames_total += second_.frames;
    status_.repeats_total += second_.repeats;
    status_.catch_up_total += second_.catch_up;
    if (++seconds_published_ % kRotateEverySeconds == 0) {
      status_.stats.rotate();
      status_.read_micros.rotate();
      status_.convert_micros.rotate();
    }
    trace::picture_second(second_);
    VideoBoard::instance().publish(status_);
    second_ = trace::PictureSecond{};
  }

  void blank() {
    const std::size_t area = static_cast<std::size_t>(setup_.width) * setup_.height;
    std::fill(nv12_.begin(), nv12_.begin() + static_cast<std::ptrdiff_t>(std::min(area, nv12_.size())),
              kBlackLuma);
    std::fill(nv12_.begin() + static_cast<std::ptrdiff_t>(std::min(area, nv12_.size())), nv12_.end(),
              kNoColour);
  }

  Setup setup_;
  mutable Mutex mutex_;
  CondVar arrived_;
  std::deque<Piece> incoming_ FOC_GUARDED_BY(mutex_);
  Piece writing_ FOC_GUARDED_BY(mutex_);  // the stream the output is writing (its samples unused)
  video::H264Parameters parameters_ FOC_GUARDED_BY(mutex_);  // the encoder's, once known
  std::uint64_t streams_ FOC_GUARDED_BY(mutex_) = 0;
  metadb_handle_ptr track_ FOC_GUARDED_BY(mutex_);
  bool track_changed_ FOC_GUARDED_BY(mutex_) = false;
  bool stopping_ FOC_GUARDED_BY(mutex_) = false;
  std::string problem_ FOC_GUARDED_BY(mutex_);
  std::atomic<bool> failed_{false};

  // The thread's own:
  VisualiserHost host_;
  HostedFrame picture_;          // the visualiser's latest picture
  std::vector<std::byte> nv12_;  // the same, as the encoder takes it
  std::vector<video::EncodedFrame> encoded_;
  Piece active_;                    // the stream frames are being made for (its samples unused)
  std::uint64_t sound_frames_ = 0;  // of that stream's sound taken so far
  std::uint64_t frames_made_ = 0;   // for that stream
  std::uint64_t encoder_fed_ = 0;   // pictures given to the encoder, ever
  std::uint64_t last_encoded_ = 0;  // the last frame of that stream that was encoded
  std::uint64_t last_key_ = 0;      // the last keyframe of that stream
  // Pictures given to the encoder whose frames have not come out yet: which stream
  // and frame each one is.
  struct Pending {
    std::uint64_t stream = 0;
    std::uint64_t number = 0;
  };
  std::deque<Pending> pending_;
  bool key_wanted_ = true;
  bool seen_picture_ = false;
  bool follows_song_ =
      false;  // the active stream follows another (the next song)  // the visualizer's first picture has come
  // The picture's clock: at clock_anchor_ it was at clock_position_ in the stream,
  // and it runs at clock_speed_ times real time.
  Clock::time_point clock_anchor_ = Clock::now();
  double clock_position_ = 0.0;
  double clock_speed_ = 1.0;
  bool host_failure_told_ = false;
  bool catching_up_ = false;
  // Figures, published once a second.
  VideoStatus status_;
  trace::PictureSecond second_;
  Clock::time_point second_started_ = Clock::now();
  Clock::time_point began_ = Clock::now();  // when the pipeline was made
  video::SendFigures last_sent_;            // the active stream's figures at the last publish
  std::uint64_t last_distinct_ = 0;
  std::uint64_t seconds_published_ = 0;
  std::thread thread_;  // last: it uses everything above
};

VideoPipeline::VideoPipeline(const Setup& setup) : worker_(std::make_shared<Worker>(setup)) {}
VideoPipeline::~VideoPipeline() = default;

std::shared_ptr<video::VideoFrames> VideoPipeline::begin_stream(std::uint32_t sample_rate,
                                                                std::uint32_t channels) {
  return worker_->begin_stream(sample_rate, channels);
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
bool VideoPipeline::failed() const {
  return worker_->failed();
}
std::string VideoPipeline::problem() const {
  return worker_->problem();
}

}  // namespace foc
