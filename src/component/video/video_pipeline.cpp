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

#include "core/attributes.h"
#include "core/log.h"
#include "core/sync.h"
#include "core/video/encode/h264_encoder.h"
#include "core/video/encode/nv12.h"
#include "core/video/stream/video_frames.h"
#include "vis_host.h"

namespace foc {
namespace {

// How long the thread sleeps when it has nothing to do: short enough that a frame
// is never late by much, long enough to cost nothing.
constexpr std::chrono::milliseconds kIdleWait{4};
// Frames made before the thread looks at what has arrived again.
constexpr std::uint64_t kMostFramesAtOnce = 8;
// The output is given its sound in bursts (a quarter of a second at a time, say), so
// the sound's head moves in steps. Frames are made at a steady pace instead, this far
// behind the head: far enough that the next burst has always arrived.
constexpr double kHoldBackSeconds = 0.5;
// Further behind than this (the start of a stream, when the device's buffer is being
// filled much faster than real time), frames are made as fast as they can be.
constexpr double kCatchUpSeconds = 1.5;
// How strongly the pace is pulled towards the hold-back, and how far it may differ
// from real time.
constexpr double kPull = 0.1;
constexpr double kSlowest = 0.9;
constexpr double kFastest = 1.1;
// Frames that may be owed after the thread was held up: more would come out as a burst.
constexpr double kMostCredit = 4.0;
// Frames a stream's queue keeps when nobody is taking them.
constexpr std::size_t kQueuedSeconds = 8;
constexpr std::uint32_t kMiddleEffort = 50;
constexpr std::uint32_t kKeyframeSeconds = 2;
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
    if (!encoder.start(encoding)) {
      fail(encoder.problem());
    } else {
      log(LogLevel::Info, "picture: {}x{} at {} frames a second, {} kbit/s, encoder \"{}\" ({})",
          setup_.width, setup_.height, setup_.frames_per_second, setup_.kbps, encoder.name(),
          encoder.hardware() ? "hardware" : "software");
    }
    blank();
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
      }
      if (!host_failure_told_ && host_.state() == VisualiserHost::State::Failed) {
        host_failure_told_ = true;
        fail(host_.problem());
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
      }
      active_ = Piece{.stream = piece.stream,
                      .frames = piece.frames,
                      .sample_rate = piece.sample_rate,
                      .channels = piece.channels,
                      .samples = {}};
      sound_frames_ = 0;
      frames_made_ = 0;
      stream_base_ = encoder_fed_;
      key_wanted_ = true;
      credit_ = 0.0;
      paced_at_ = std::chrono::steady_clock::now();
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

  // The frame number frames may be made up to right now: a steady pace, a little
  // behind the sound's head.
  [[nodiscard]] std::uint64_t frames_allowed() {
    const auto now = std::chrono::steady_clock::now();
    const double elapsed = std::chrono::duration<double>(now - std::exchange(paced_at_, now)).count();
    const std::uint64_t due = frames_due();
    if (due <= frames_made_) {
      credit_ = 0.0;
      return frames_made_;
    }
    const double rate = setup_.frames_per_second;
    const double behind = static_cast<double>(due - frames_made_) / rate;
    if (behind > kCatchUpSeconds) {
      credit_ = 0.0;
      return std::min(due, frames_made_ + kMostFramesAtOnce);
    }
    // Close to the head: slower than real time when nearer than the hold-back,
    // faster when further, so that the distance settles there.
    const double pace = std::clamp(1.0 + (kPull * (behind - kHoldBackSeconds)), kSlowest, kFastest);
    credit_ = std::min(credit_ + (elapsed * rate * pace), kMostCredit);
    const auto whole = static_cast<std::uint64_t>(credit_);
    credit_ -= static_cast<double>(whole);
    return std::min(due, frames_made_ + whole);
  }

  // Encodes the frames before number `until`, each showing the visualiser's latest
  // picture, with the visualiser's clock at that frame's time.
  void make_frames(video::H264Encoder& encoder, std::uint64_t until) {
    if (active_.frames == nullptr) {
      return;
    }
    while (frames_made_ < until) {
      host_.set_clock(static_cast<double>(frames_made_) / setup_.frames_per_second);
      if (host_.latest(picture_.number, picture_) && std::cmp_equal(picture_.width, setup_.width) &&
          std::cmp_equal(picture_.height, setup_.height)) {
        video::bgra_to_nv12(picture_.pixels, setup_.width, setup_.height, nv12_);
      }
      encoded_.clear();
      if (!encoder.encode(nv12_, std::exchange(key_wanted_, false), encoded_)) {
        fail(encoder.problem());
        return;
      }
      ++encoder_fed_;
      ++frames_made_;
      for (video::EncodedFrame& frame : encoded_) {
        // The encoder numbers every picture it was ever given; a stream's frames
        // are numbered from its own start. A frame from before this stream began
        // belongs to one that has ended.
        if (frame.number >= stream_base_) {
          frame.number -= stream_base_;
          active_.frames->push(std::move(frame));
        }
      }
    }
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
  std::uint64_t stream_base_ = 0;   // the encoder's number for that stream's first frame
  bool key_wanted_ = true;
  double credit_ = 0.0;  // frames the pace has allowed and that are not yet made
  std::chrono::steady_clock::time_point paced_at_ = std::chrono::steady_clock::now();
  bool host_failure_told_ = false;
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
