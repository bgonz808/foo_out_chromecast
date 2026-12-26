// Playback > Chromecast picture test: the cast picture made and packaged exactly as for
// a device - visualizer, encoder, sound as FLAC beside it - from whatever foobar2000
// is playing, through any output, written to a file instead of sent. 30 seconds;
// the Video page shows its figures as for a real cast. No device is involved.
//
// The sound is taken from foobar2000's visualization feed as it plays, given to the
// picture pipeline as the output would give it, and packaged a second behind, the way
// the stream server sends a stream behind what has been written.
#include <SDK/foobar2000.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "component/settings.h"
#include "compose/seek_watch.h"
#include "copy_graphics.h"
#include "core/attributes.h"
#include "core/diagnostics/moved_bytes.h"
#include "core/diagnostics/own_heap.h"
#include "core/pcm_stream.h"
#include "core/sync.h"
#include "core/thread_name.h"
#include "core/timing/start_rules.h"
#include "core/video/gpu/canvas_card.h"
#include "core/video/package/av_muxer.h"
#include "core/video/stream/video_frames.h"
#include "host/copy_reads.h"
#include "video_board.h"
#include "video_pipeline.h"
#include "video_settings.h"
#include "visualizers/visualizer_choices.h"

namespace foc {
namespace {

using Clock = std::chrono::steady_clock;

constexpr GUID kTestCommand = {0x5e2c8a71, 0x40d3, 0x4b9e, {0x8f, 0x12, 0x6a, 0xd4, 0x37, 0xc0, 0x9b, 0x55}};
// 30 s unless the (unlisted) setting below says otherwise: longer runs are for
// testing what stops the picture (a locked screen, another desktop, ...).
constexpr std::int64_t kTestSeconds = 30;
constexpr std::int64_t kShortestTest = 10;
constexpr std::int64_t kLongestTest = 900;
constexpr const char* kTestSecondsKey = "foo_out_chromecast.video.picture_test_seconds";
constexpr const char* kTestIdleSecondsKey = "foo_out_chromecast.video.picture_test_idle_seconds";
// A test aid: no sound from this second of the test, for this many seconds (as a pause).
constexpr const char* kTestPauseAtKey = "foo_out_chromecast.video.picture_test_pause_at";
constexpr const char* kTestPauseSecondsKey = "foo_out_chromecast.video.picture_test_pause_seconds";
// A test aid: sound given as at a cast's cold start (see Burst): 1, the start; 2, and the
// lead built after it; 3, the start with a device that begins on its own (a skip in its
// queue), whatever the picture holds.
constexpr const char* kBurstKey = "foo_out_chromecast.video.picture_test_burst";
// A test aid: frames made on demand (VideoPipeline::Setup::stepped).
constexpr const char* kSteppedKey = "foo_out_chromecast.video.picture_test_stepped";
// A test aid: a GDI visualizer's pictures in memory, as before 0.0.56 (before and after).
// A test aid: OpenGL pictures as on a driver without the Direct3D interop.
// A test aid: an OpenGL picture drawn straight into the shared ring's texture.
constexpr const char* kGlDirectKey = "foo_out_chromecast.video.picture_test_gl_direct";
constexpr const char* kGlReadbackKey = "foo_out_chromecast.video.picture_test_gl_readback";
constexpr const char* kCanvasInMemoryKey = "foo_out_chromecast.video.picture_test_canvas_in_memory";
// A test aid: a GDI canvas's whole-window sideways scrolls moved like any other, not rolled.
constexpr const char* kNoRollKey = "foo_out_chromecast.video.picture_test_no_roll";
// On: each preset the visualizer reads is an event - which preset drew when (copy_reads.h).
constexpr const char* kNoteReadsKey = "foo_out_chromecast.video.picture_test_note_reads";
// (A test aid: so many seconds in, the pipeline is retuned to this size limit - kilopixels, 0 whole - as the
// Visualizers page's Apply does for a Render change: no new stream.)
constexpr const char* kRetuneAtKey = "foo_out_chromecast.video.picture_test_retune_at";
constexpr const char* kRetuneKpxKey = "foo_out_chromecast.video.picture_test_retune_kpx";
// (A test aid: so many seconds in, another visualizer - this GUID - is swapped into the running
// picture, as a visualizer chosen while casting is: no new stream.)
constexpr const char* kSwitchAtKey = "foo_out_chromecast.video.picture_test_switch_at";
constexpr const char* kSwitchToKey = "foo_out_chromecast.video.picture_test_switch_to";
// (A test aid: so many seconds in, the layout turns - Now playing to the Timeline with Cases, or the
// Timeline to Now playing - made again in the running picture, as Apply on Render > Layout is.)
constexpr const char* kLayoutAtKey = "foo_out_chromecast.video.picture_test_layout_at";
constexpr std::chrono::milliseconds kTick{20};
// A FOC_ALLOC_SITES build counts our allocations by call stack from this far into the test
// (past the set-up), until its end (own_heap.h).
constexpr std::chrono::seconds kSitesFrom{5};
// The packaging runs this far behind the sound that has arrived, like the server.
constexpr double kSendBehindSeconds = 1.0;
constexpr std::chrono::milliseconds kVideoPatience{0};
constexpr std::chrono::milliseconds kEndPatience{0};
constexpr unsigned kBitsPerSample = 16;
constexpr std::uint16_t kMostChannels = 2;

std::filesystem::path test_file() {
  std::wstring folder(MAX_PATH + 1, L'\0');
  folder.resize(GetTempPathW(static_cast<DWORD>(folder.size()), folder.data()));
  return std::filesystem::path(folder) / L"foo_out_chromecast-picture-test.mp4";
}

std::atomic<bool> g_running{false};

void write_out(std::ofstream& file, std::span<const std::byte> bytes) {
  // A stream writes chars; std::byte and char may alias.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// Gives the pipeline its sound the way the output does at a cast's cold start: the
// first seconds are collected (the output fills its buffer), then 2 s go at once, 3 s
// more over the next second (the lead being built), then real time (mode 1). Mode 2
// goes on as the output does after the start: a device plays from a second after it,
// and the sound is kept ahead of it by start_rules::ramped_lead_ms to kRampTarget -
// sent at twice real time while that deepens, the picture made as fast. (The sound
// comes from foobar2000 at real time, so to be that far ahead the device starts that
// much later: kRampTarget is collected first.) Mode 0: as it comes.
class Burst {
 public:
  explicit Burst(int mode) : mode_(mode) {}

  // Sound that has just arrived in, what the pipeline gets now out (possibly none).
  // How much of what was given is held back before it is packaged: a second, as the
  // server sends behind what has been written; with the burst nothing (the server
  // sends what the output gives it at once).
  [[nodiscard]] std::size_t keep(const PcmFormat& format) const noexcept {
    return mode_ != 0
               ? 0
               : static_cast<std::size_t>(kSendBehindSeconds * format.sample_rate) * format.bytes_per_frame();
  }

  // Where a device would be playing the stream at `now`: from when it begins (note_made),
  // at real time. Before that, at 0; without the burst, no device.
  [[nodiscard]] double device_seconds(Clock::time_point now) const noexcept {
    if (mode_ == 0 || !began_) {
      return 0.0;
    }
    return std::chrono::duration<double>(now - *began_).count();
  }

  // How far the picture has been made: the device begins as the output lets it - a second
  // after the first seconds go at the earliest, and once the picture is made to its margin
  // or as far as the sound given lets it (start_rules::enough_to_play's rule). Mode 3: at
  // that second whatever the picture holds (a device that begins on its own: a skip played
  // in its queue).
  void note_made(double picture_seconds, Clock::time_point now) noexcept {
    constexpr double kMillisecondsPerSecond = 1000.0;
    constexpr int kOnItsOwn = 3;
    if (mode_ == 0 || !started_ || began_ || rate_ == 0 || channels_ == 0) {
      return;
    }
    if (std::chrono::duration<double>(now - first_).count() < collect() + kDeviceStarts) {
      return;
    }
    const double given_seconds = static_cast<double>(given_) / channels_ / rate_;
    const double margin = static_cast<double>(start_rules::kPictureStartAheadMs) / kMillisecondsPerSecond;
    const double short_of_sound =
        static_cast<double>(start_rules::kPictureShortOfSoundMs) / kMillisecondsPerSecond;
    if (mode_ == kOnItsOwn || picture_seconds >= std::min(margin, given_seconds - short_of_sound)) {
      began_ = now;
    }
  }

  [[nodiscard]] std::span<const audio_sample> pass(std::span<const audio_sample> arrived FOC_LIFETIMEBOUND,
                                                   unsigned channels, unsigned rate,
                                                   Clock::time_point now) FOC_LIFETIMEBOUND {
    if (mode_ == 0) {
      return arrived;
    }
    constexpr double kAtOnce = 2.0;
    constexpr double kQuickly = 3.0;
    constexpr double kQuicklyOver = 1.0;
    constexpr double kMillisecondsPerSecond = 1000.0;
    if (!started_) {
      started_ = true;
      first_ = now;
      channels_ = channels;
      rate_ = rate;
    }
    // (Kept in one vector, read from the front: a deque of samples is a small block of
    // the heap for every few of them.)
    if (front_ > held_.size() / 2) {
      held_.erase(held_.begin(), held_.begin() + static_cast<std::ptrdiff_t>(front_));
      front_ = 0;
    }
    held_.insert(held_.end(), arrived.begin(), arrived.end());
    const double since = std::chrono::duration<double>(now - first_).count();
    double seconds = 0.0;
    if (since >= collect()) {
      const double after = since - collect();
      if (after < kQuicklyOver) {
        seconds = kAtOnce + (kQuickly * after / kQuicklyOver);
      } else if (mode_ != 2) {  // (1, and 3: the same sound)
        seconds = kAtOnce + kQuickly + (after - kQuicklyOver);
      } else {
        const double played = after - kDeviceStarts;  // (kQuicklyOver: the device starts as the rush ends)
        const auto steady =
            std::chrono::milliseconds(static_cast<std::int64_t>(played * kMillisecondsPerSecond));
        seconds = played + (start_rules::ramped_lead_ms(kRampTarget, steady) / kMillisecondsPerSecond);
      }
    }
    const auto due = static_cast<std::size_t>(seconds * rate) * channels;
    const std::size_t take = due > given_ ? std::min(due - given_, held_.size() - front_) : 0;
    given_ += take;
    const std::span<const audio_sample> taken = std::span<const audio_sample>(held_).subspan(front_, take);
    out_.assign(taken.begin(), taken.end());
    front_ += take;
    return out_;
  }

 private:
  static constexpr double kDeviceStarts = 1.0;
  static constexpr std::uint32_t kRampTarget = 20000;  // ms: the lead a cast deepens to by default

  // What is collected before anything goes.
  [[nodiscard]] double collect() const noexcept {
    constexpr double kCollect = 5.0;
    constexpr double kMillisecondsPerSecond = 1000.0;
    return mode_ == 2 ? (kRampTarget / kMillisecondsPerSecond) + kDeviceStarts : kCollect;
  }

  int mode_;
  unsigned channels_ = 0;
  unsigned rate_ = 0;
  bool started_ = false;
  Clock::time_point first_;
  std::optional<Clock::time_point> began_;  // the device (note_made)
  std::vector<audio_sample> held_;
  std::size_t front_ = 0;  // where what is held begins
  std::vector<audio_sample> out_;
  std::size_t given_ = 0;  // samples given in all
};

// The stream's header goes first, once the first keyframe has come; until then the
// sound waits (the pipeline is fed meanwhile, so the keyframe can come). Never blocks.
// What our code asks of the heap during the test, past its set-up (kSitesFrom): how many
// allocations a second, and what it holds at the end - in any build; in a FOC_ALLOC_SITES
// build also by call stack, written beside the test's file (own_heap.h). And what it copied
// meanwhile, by stage (moved_bytes.h): the Resources page's "Copies".
class HeapWatch {
 public:
  void at(Clock::duration into_test) {
    if (!watching_ && into_test >= kSitesFrom) {
      watching_ = true;
      from_ = own_heap::figures();
      moved_from_ = moved::totals();
      since_ = Clock::now();
      own_heap::record_sites(true);
    }
  }

  void tell(VideoBoard& board, const std::filesystem::path& sites) const {
    if (own_heap::write_sites(sites.c_str())) {
      board.add_event("Picture test: our allocations by call stack written to " + sites.string());
    }
    if (!watching_) {
      return;
    }
    constexpr double kMegabyte = 1024.0 * 1024.0;
    const own_heap::Figures now = own_heap::figures();
    const double took = std::max(std::chrono::duration<double>(Clock::now() - since_).count(), 1e-3);
    board.add_event(std::format(
        "Picture test: our allocations {:.0f} a second (from {} s on); our heap {:.1f} MB in {} blocks",
        static_cast<double>(now.allocations - from_.allocations) / took, kSitesFrom.count(),
        static_cast<double>(now.bytes) / kMegabyte, now.blocks));
    const std::array<std::uint64_t, moved::kStages> moved_now = moved::totals();
    std::string stages;
    std::uint64_t copied = 0;
    for (std::size_t stage = 0; stage < moved::kStages; ++stage) {
      const std::uint64_t bytes = moved_now.at(stage) - moved_from_.at(stage);
      copied += bytes;
      if (bytes != 0) {
        stages += std::format("{}{} {:.1f}", stages.empty() ? "" : ", ",
                              moved::name(static_cast<moved::Stage>(stage)),
                              static_cast<double>(bytes) / kMegabyte / took);
      }
    }
    board.add_event(std::format("Picture test: copies {:.1f} MB/s ({})",
                                static_cast<double>(copied) / kMegabyte / took,
                                stages.empty() ? std::string("none") : stages));
  }

 private:
  bool watching_ = false;
  own_heap::Figures from_;
  std::array<std::uint64_t, moved::kStages> moved_from_{};
  Clock::time_point since_;
};

// A GDI visualizer's canvas on its way to the card over the test: how much went up, and
// how often the whole of it (copy_graphics.h, canvas_card.h).
void tell_canvas(VideoBoard& board, const GraphicsFigures& from, Clock::time_point since) {
  const GraphicsFigures now = graphics_figures();
  const std::uint64_t pictures = now.canvas_pictures - from.canvas_pictures;
  if (pictures == 0) {
    return;
  }
  constexpr double kMegabyte = 1024.0 * 1024.0;
  const double took = std::max(std::chrono::duration<double>(Clock::now() - since).count(), 1e-3);
  const double megabytes = static_cast<double>(now.canvas_bytes - from.canvas_bytes) / kMegabyte;
  board.add_event(std::format(
      "Picture test: GDI canvas to the card: {} pictures, whole {} (new {}, two scrolls {}, painted outside "
      "{}, "
      "no copy on the card {}, unrolled {}), scrolls moved on the card {}, rolled {}; uploaded {:.0f} MB, "
      "{:.1f} MB a second",
      pictures, now.canvas_whole - from.canvas_whole, now.canvas_whole_new - from.canvas_whole_new,
      now.canvas_whole_two_scrolls - from.canvas_whole_two_scrolls,
      now.canvas_whole_painted_outside - from.canvas_whole_painted_outside,
      now.canvas_whole_no_overlap - from.canvas_whole_no_overlap,
      now.canvas_whole_unrolled - from.canvas_whole_unrolled, now.canvas_moves - from.canvas_moves,
      now.canvas_rolls - from.canvas_rolls, megabytes, megabytes / took));
}

bool header_written(video::AvMuxer& muxer, std::uint64_t& written, std::ofstream& file) {
  if (written != 0) {
    return true;
  }
  const std::vector<std::byte> header = muxer.header(kVideoPatience);
  if (header.empty()) {
    return false;
  }
  written += header.size();
  write_out(file, header);
  return true;
}

// The packaging - the stream's header, then fragments of what is more than `keep` bytes
// old - on a thread of its own, as the server's is: a fragment may wait for its frames
// (at a start) without holding up the sound. On the test's own thread it was held up
// seconds by the burst's fragments (2160p HEVC, the encoder ready only as the burst came),
// and foobar2000's visualization feed no longer had the sound the test asked for next:
// none came after that (measured 2026-12-03).
class Packager {
 public:
  Packager(video::AvMuxer& muxer FOC_LIFETIMEBOUND, std::ofstream& file FOC_LIFETIMEBOUND, std::size_t keep,
           std::size_t frame_bytes)
      : muxer_(&muxer), file_(&file), keep_(keep), frame_bytes_(std::max<std::size_t>(frame_bytes, 1)) {
    thread_ = std::thread([this] { run(); });
  }
  Packager(const Packager&) = delete;
  Packager& operator=(const Packager&) = delete;
  Packager(Packager&&) = delete;
  Packager& operator=(Packager&&) = delete;
  ~Packager() {
    try {
      (void)finish();
    } catch (const std::exception&) {  // NOLINT(bugprone-empty-catch): a test's stream, ended either way
    }
  }

  void give(std::span<const std::byte> pcm) FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      pending_.insert(pending_.end(), pcm.begin(), pcm.end());
    }
    more_.notify_one();
  }

  // What is left packaged and the stream finished (after the thread is done); the bytes
  // written in all.
  std::uint64_t finish() FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      done_ = true;
    }
    more_.notify_one();
    if (!thread_.joinable()) {
      return written_;
    }
    thread_.join();
    take_pending();
    if (header_written(*muxer_, written_, *file_)) {
      muxer_->add(waiting_, kVideoPatience, out_);
      muxer_->finish(kEndPatience, out_);
      written_ += out_.size();
      write_out(*file_, out_);
      out_.clear();
    }
    return written_;
  }

 private:
  void run() FOC_EXCLUDES(mutex_) {
    name_this_thread(L"foo_out_chromecast: picture test packaging");
    for (;;) {
      {
        MutexLock lock(mutex_);
        while (pending_.empty() && !done_) {
          more_.wait(lock);
        }
        if (done_) {
          return;
        }
      }
      take_pending();
      if (waiting_.size() > keep_ && header_written(*muxer_, written_, *file_)) {
        const std::size_t take = ((waiting_.size() - keep_) / frame_bytes_) * frame_bytes_;
        muxer_->add(std::span<const std::byte>(waiting_).first(take), kVideoPatience, out_);
        written_ += out_.size();
        write_out(*file_, out_);
        out_.clear();
        waiting_.erase(waiting_.begin(), waiting_.begin() + static_cast<std::ptrdiff_t>(take));
      }
    }
  }

  void take_pending() FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      taking_.swap(pending_);
    }
    waiting_.insert(waiting_.end(), taking_.begin(), taking_.end());
    taking_.clear();
  }

  video::AvMuxer* muxer_;
  std::ofstream* file_;
  const std::size_t keep_;
  const std::size_t frame_bytes_;
  Mutex mutex_;
  CondVar more_;
  std::vector<std::byte> pending_ FOC_GUARDED_BY(mutex_);  // given, not yet taken
  bool done_ FOC_GUARDED_BY(mutex_) = false;
  // (The packaging thread's own, then finish()'s.)
  std::vector<std::byte> taking_;
  std::vector<std::byte> waiting_;  // taken, not yet packaged
  std::vector<std::byte> out_;
  std::uint64_t written_ = 0;
  std::thread thread_;  // last: it uses everything above
};

// The test itself, on a thread of its own.
// A test aid: the pipeline is kept this long with no sound after the test, as after a cast
// when playback has stopped (to measure what it costs while idle).
void idle_tail(VideoBoard& board, VideoPipeline* pipeline) {
  const auto idle = std::chrono::seconds(std::clamp<std::int64_t>(
      fb2k::configStore::get()->getConfigInt(kTestIdleSecondsKey, 0), 0, kLongestTest));
  if (idle.count() > 0) {
    board.add_event("Picture test: idle for " + std::to_string(idle.count()) + " s");
    if (pipeline != nullptr) {
      pipeline->end_streams();  // as when playback stops: the pipeline may come to rest
    }
    std::this_thread::sleep_for(idle);
  }
}

// As the output does: a new track is named just before its sound is given (tracks
// joined into one stream, as with gapless playback).
void follow_track(VideoPipeline& pipeline, metadb_handle_ptr& playing) {
  metadb_handle_ptr now = last_new_track();
  if (now.is_valid() && now != playing) {
    playing = std::move(now);
    pipeline.set_track(playing);
  }
}

// The pipeline as the output makes it, with the figures written each second when the
// cast simulator runs.
std::unique_ptr<VideoPipeline> make_pipeline(const GUID& visualiser, const settings::PictureFormat& format,
                                             bool write_seconds) {
  // The visualizer's own choices folded in, as a cast's are (output_chromecast.cpp,
  // begin_picture): its encoder effort, size and FPS target (the Visualizers page).
  settings::PictureFormat applied = format;
  visualizers::apply_to(visualiser, applied);
  VideoPipeline::Setup setup = VideoPipeline::from(visualiser, applied);
  setup.write_seconds = write_seconds;
  setup.stepped = setup.stepped || fb2k::configStore::get()->getConfigInt(kSteppedKey, 0) != 0;
  set_gl_interop(fb2k::configStore::get()->getConfigInt(kGlReadbackKey, 0) == 0);
  set_gl_direct(fb2k::configStore::get()->getConfigInt(kGlDirectKey, 0) != 0);
  set_canvas_on_card(fb2k::configStore::get()->getConfigInt(kCanvasInMemoryKey, 0) == 0);
  CanvasCard::set_rolling(fb2k::configStore::get()->getConfigInt(kNoRollKey, 0) == 0);
  set_note_reads(fb2k::configStore::get()->getConfigInt(kNoteReadsKey, 0) != 0);
  return std::make_unique<VideoPipeline>(setup);
}

// Whether the test's sound is paused now (picture_test_pause_at / _seconds).
bool in_pause(Clock::time_point started, std::chrono::seconds at, std::chrono::seconds length) {
  const Clock::duration into = Clock::now() - started;
  return length.count() > 0 && into >= at && into < at + length;
}

// The test aids that change the running picture at a set second, as the pages do while a cast
// plays: a retune (kRetuneAtKey), another visualizer (kSwitchAtKey). Each once.
class ChangesAt {
 public:
  ChangesAt()
      : retune_at_(fb2k::configStore::get()->getConfigInt(kRetuneAtKey, 0)),
        switch_at_(fb2k::configStore::get()->getConfigInt(kSwitchAtKey, 0)),
        layout_at_(fb2k::configStore::get()->getConfigInt(kLayoutAtKey, 0)),
        switch_to_(fb2k::configStore::get()->getConfigGUID(kSwitchToKey)),
        retune_kpx_(static_cast<std::uint32_t>(fb2k::configStore::get()->getConfigInt(kRetuneKpxKey, 0))) {}

  void apply(VideoPipeline& pipeline, Clock::duration since, const settings::PictureFormat& wanted,
             const GUID& visualiser, VideoBoard& board) {
    if (!retuned_ && retune_at_.count() > 0 && since >= retune_at_) {
      retuned_ = true;
      settings::PictureFormat format = wanted;
      visualizers::apply_to(visualiser, format);
      format.draw_budget_kpx = retune_kpx_;
      format.draw_smaller = false;
      pipeline.retune(format);
    }
    if (!switched_ && switch_at_.count() > 0 && switch_to_ != pfc::guid_null && since >= switch_at_) {
      switched_ = true;
      settings::PictureFormat format = wanted;
      visualizers::apply_to(switch_to_, format);
      board.add_event("Picture test: another visualizer asked for, the stream going on");
      pipeline.switch_visualiser(switch_to_, format);
    }
    if (!relaid_ && layout_at_.count() > 0 && since >= layout_at_) {
      relaid_ = true;
      settings::PictureFormat format = wanted;
      visualizers::apply_to(visualiser, format);
      format.layout_choice.timeline = !format.layout_choice.timeline;
      format.layout_choice.cases = format.layout_choice.timeline;
      board.add_event("Picture test: another layout asked for, the stream going on");
      pipeline.recompose(format);
    }
  }

 private:
  std::chrono::seconds retune_at_;
  std::chrono::seconds switch_at_;
  std::chrono::seconds layout_at_;
  GUID switch_to_;
  std::uint32_t retune_kpx_;
  bool retuned_ = false;
  bool switched_ = false;
  bool relaid_ = false;
};

void run_test(GUID visualiser, metadb_handle_ptr playing, int burst_on,
              settings::PictureFormat format_wanted) {
  name_this_thread(L"foo_out_chromecast: picture test");
  VideoBoard& board = VideoBoard::instance();
  visualisation_stream::ptr feed;
  try {
    visualisation_manager::get()->create_stream(feed, 0);
  } catch (const std::exception&) {
    feed.release();
  }
  if (feed.is_empty()) {
    board.add_event("Picture test: no sound to take (visualization feed unavailable)");
    g_running.store(false);
    return;
  }
  const std::filesystem::path path = test_file();
  std::ofstream file(path, std::ios::binary);
  if (!file) {
    board.add_event("Picture test: cannot write " + path.string());
    g_running.store(false);
    return;
  }
  std::unique_ptr<VideoPipeline> pipeline;
  std::shared_ptr<video::VideoFrames> frames;
  std::unique_ptr<video::AvMuxer> muxer;
  PcmFormat format{};
  std::unique_ptr<Packager> packager;  // (after the muxer and the file: it goes first)
  std::vector<std::byte> converted;
  audio_chunk_impl chunk;
  Burst burst(burst_on);
  double fed_until = -1.0;
  std::uint64_t written = 0;
  const std::chrono::seconds length{std::clamp<std::int64_t>(
      fb2k::configStore::get()->getConfigInt(kTestSecondsKey, kTestSeconds), kShortestTest, kLongestTest)};
  const auto started = Clock::now();
  const std::chrono::seconds pause_at{fb2k::configStore::get()->getConfigInt(kTestPauseAtKey, 0)};
  const std::chrono::seconds pause_for{fb2k::configStore::get()->getConfigInt(kTestPauseSecondsKey, 0)};
  ChangesAt changes;
  board.add_event("Picture test: started, " + std::to_string(length.count()) + " s");
  HeapWatch heap;
  const GraphicsFigures canvas_from = graphics_figures();
  while (Clock::now() - started < length) {
    std::this_thread::sleep_for(kTick);
    heap.at(Clock::now() - started);
    double now = 0.0;
    if (!feed->get_absolute_time(now)) {
      continue;  // nothing playing
    }
    if (fed_until < 0.0 || now < fed_until) {
      fed_until = now;
      continue;
    }
    if (in_pause(started, pause_at, pause_for)) {
      fed_until = now;  // paused: the sound meanwhile is not given
      continue;
    }
    if (now <= fed_until || !feed->get_chunk_absolute(chunk, fed_until, now - fed_until) ||
        chunk.get_sample_count() == 0) {
      continue;
    }
    fed_until += static_cast<double>(chunk.get_sample_count()) / chunk.get_srate();
    if (muxer == nullptr) {
      format = PcmFormat{
          .sample_rate = chunk.get_srate(),
          .channels = static_cast<std::uint16_t>(std::min<unsigned>(chunk.get_channels(), kMostChannels)),
          .bits_per_sample = kBitsPerSample};
      pipeline = make_pipeline(visualiser, format_wanted, burst_on != 0);
      frames = pipeline->begin_stream(format.sample_rate, format.channels);
      pipeline->set_track(playing);  // as the output does: what the visualizer may show
      muxer = std::make_unique<video::AvMuxer>(format, *frames, 0);
      muxer->short_fragments();  // as the server does
      // Packaged a second behind what has arrived, as the server sends behind what has
      // been written; with the burst at once (the server sends what the output gives).
      packager = std::make_unique<Packager>(*muxer, file, burst.keep(format), format.bytes_per_frame());
    }
    if (chunk.get_channels() != format.channels || chunk.get_srate() != format.sample_rate) {
      break;  // a change of format: the test ends there
    }
    const std::span<const audio_sample> samples =
        burst.pass(std::span<const audio_sample>(chunk.get_data(), chunk.get_used_size()), format.channels,
                   format.sample_rate, Clock::now());
    follow_track(*pipeline, playing);
    changes.apply(*pipeline, Clock::now() - started, format_wanted, visualiser, board);
    // The device's position, as the output tells it (the picture gives up what it would
    // reach first) - begun as the output would let it.
    burst.note_made(static_cast<double>(frames->decided_through()) /
                        std::max<std::uint32_t>(frames->frames_per_second(), 1),
                    Clock::now());
    frames->note_played(static_cast<std::uint64_t>(burst.device_seconds(Clock::now()) * format.sample_rate));
    pipeline->sound(samples);
    converted.clear();
    convert_float_to_pcm(samples, kBitsPerSample, converted);
    packager->give(converted);
  }
  heap.tell(board, path.parent_path() / L"foo_out_chromecast-alloc-sites.txt");
  tell_canvas(board, canvas_from, started);
  if (packager != nullptr) {
    written = packager->finish();
    packager.reset();
  }
  file.close();
  idle_tail(board, pipeline.get());
  board.add_event(muxer == nullptr ? std::string("Picture test: nothing was playing")
                                   : "Picture test: " + std::to_string(written / 1024) + " KB written to " +
                                         path.string());
  pipeline.reset();
  g_running.store(false);
}

// The SDK's service classes and registration macros expand to code this project's
// lint rules would reject.
// NOLINTBEGIN
class PictureTestCommand : public mainmenu_commands {
 public:
  t_uint32 get_command_count() override { return 1; }
  GUID get_command(t_uint32) override { return kTestCommand; }
  void get_name(t_uint32, pfc::string_base& out) override { out = "Chromecast picture test"; }
  bool get_description(t_uint32, pfc::string_base& out) override {
    out =
        "Makes the cast picture from what is playing, as for a Chromecast, for 30 s, into a file in the "
        "temporary folder. Figures: Preferences > Output > Chromecast > Video.";
    return true;
  }
  GUID get_parent() override { return mainmenu_groups::playback; }
  void execute(t_uint32, service_ptr_t<service_base>) override {
    const GUID visualiser = visualizers::in_use();
    if (visualiser == pfc::guid_null) {
      VideoBoard::instance().add_event(
          "Picture test: choose a visualizer first (Chromecast preview, right-click; foobar2000's "
          "Spectrum is not installed)");
      return;
    }
    if (g_running.exchange(true)) {
      return;  // one at a time
    }
    metadb_handle_ptr playing;
    (void)playback_control::get()->get_now_playing(playing);
    const int burst = static_cast<int>(fb2k::configStore::get()->getConfigInt(kBurstKey, 0));
    std::thread(run_test, visualiser, playing, burst, settings::picture_format()).detach();
  }
};

mainmenu_commands_factory_t<PictureTestCommand> g_picture_test;
// NOLINTEND

}  // namespace
}  // namespace foc
