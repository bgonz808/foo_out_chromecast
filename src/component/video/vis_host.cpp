#include "vis_host.h"

#include <SDK/component.h>
#include <SDK/configStore.h>

#include <dwmapi.h>
#include <intrin.h>
#include <processthreadsapi.h>
#include <timeapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "copy_graphics.h"
#include "core/attributes.h"
#include "core/diagnostics/moved_bytes.h"
#include "core/diagnostics/resource_ledger.h"
#include "core/log.h"
#include "core/sync.h"
#include "core/thread_name.h"
#include "core/timing/life_stages.h"
#include "core/video/host/audio_window.h"
#include "core/video/host/own_limit.h"
#include "core/video/host/step_rules.h"
#include "core/video/stream/frame_timing.h"
#include "host/copy_reads.h"
#include "host/stand_in_playlists.h"
#include "layout_colours.h"
#include "pacing/copy_time.h"
#include "safety/visualizer_guard.h"
#include "video_board.h"
#include "video_settings.h"

namespace foc {
namespace {

// Our hidden windows: never in the taskbar or Alt+Tab, never activated, and passed over
// by anything checking what covers what.
constexpr DWORD kHostedStyle = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT;

// While a visualizer is hosted, foobar2000 runs at full speed. Windows slows down a
// process whose windows are all covered or minimized and that plays no sound of its
// own (it plays to the TV): efficiency cores, a lower clock, and coarse 15.6 ms timers
// whatever it asks for. The cast is watched on the TV, so none of that applies.
std::atomic<int> g_full_speed_users{0};

class FullSpeed {
 public:
  static void begin() {
    if (g_full_speed_users.fetch_add(1) != 0) {
      return;
    }
    PROCESS_POWER_THROTTLING_STATE state{.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION,
                                         .ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED |
                                                        PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION,
                                         .StateMask = 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
    timeBeginPeriod(1);
  }
  static void end() {
    if (g_full_speed_users.fetch_sub(1) != 1) {
      return;
    }
    timeEndPeriod(1);
    // Back to Windows' own judgement.
    PROCESS_POWER_THROTTLING_STATE state{
        .Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION, .ControlMask = 0, .StateMask = 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
  }
};

using Clock = std::chrono::steady_clock;

constexpr const wchar_t* kHostWindowClass = L"foo_out_chromecast.vis_host";
// The longest a copy's thread sleeps while something is due (a guard; it is woken
// when anything arrives).
constexpr long long kLongestSleepMs = 1000;
// The sound the visualizer can read: what its picture still wants - from the time it
// was last told, less how far back of that it reads - in room that grows only while
// that is more than there is, and goes after a calm (core/video/host/audio_window.h).
// At a cast's cold start the output delivers 5 s ahead at once, while the picture's
// clock is still at the start: all of it is kept (with less, the visualizer read
// silence there and drew the same empty picture for seconds: measured). At most 16 MB
// (8 on 32-bit): 10 s of the most the output takes, 24-bit 192 kHz stereo (1.54 MB a
// second as float), 45 s of CD sound; the picture gives up the frames whose sound was
// written over there (the pipeline: frames_given_up).
constexpr video::AudioWindow::Limits kSoundRoom{.most_bytes = sizeof(void*) == 4 ? std::size_t{8} << 20U
                                                                                 : std::size_t{16} << 20U};
// How far before the time it is told a visualizer reads, until it has read any; and
// what is kept behind that besides.
constexpr double kGuessBackSeconds = 1.0;
constexpr double kBackMarginSeconds = 0.25;
// The copy's clock runs this far behind the end of the sound it has been given, so
// that what it asks for around "now" has arrived.
constexpr double kClockLagSeconds = 0.05;
constexpr std::uint32_t kDefaultRate = 44100;
constexpr std::size_t kGuidText = 40;  // "{XXXXXXXX-...}" and its end

// ---------------------------------------------------------------------------------
// The story a copy is told: the sound, the time, what is playing. Shared by the host,
// which writes it, and the stand-in services, through which the copy reads it.
class Story {
 public:
  void give_sound(std::span<const float> interleaved, std::uint32_t rate, std::uint32_t channels, double time)
      FOC_EXCLUDES(mutex_) {
    constexpr double kGapSeconds = 0.005;
    const MutexLock lock(mutex_);
    if (sound_ == nullptr || sound_->sample_rate() != rate || sound_->channels() != channels) {
      sound_ = std::make_unique<video::AudioWindow>(rate, channels, kSoundRoom);
      sound_->restart(time);
    } else if (std::abs(time - sound_->end()) > kGapSeconds) {
      sound_->restart(time);  // a jump in the stream: what was held is from elsewhere
      last_told_ = time;      // and the clock may start again from there
      ++clock_figures_.sound_restarts;
    }
    const Clock::time_point now = Clock::now();
    sound_->keep_from(wanted_from(now));
    sound_->append(interleaved);
    sound_->tend(now);
    ++clock_figures_.feeds;
    if (clock_follows_sound_) {
      clock_ = sound_->end() - kClockLagSeconds;
      clock_set_ = Clock::now();
    }
  }

  // From here on the clock is whoever calls this's to set. Moved on by more than a
  // picture's time (`frame_seconds`) from where it would be, it counts as a jump.
  void set_clock(double time, double speed, double frame_seconds) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    const double was = clock_ + (std::chrono::duration<double>(Clock::now() - clock_set_).count() * speed_);
    if (!clock_follows_sound_ && time - was > frame_seconds) {
      ++clock_figures_.jumps;
    }
    clock_follows_sound_ = false;
    clock_ = time;
    speed_ = speed;
    clock_set_ = Clock::now();
  }
  // Frames on demand: the clock stands at `time` until it is stepped again.
  void step_clock(double time) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    clock_follows_sound_ = false;
    clock_ = time;
    speed_ = 0.0;
    clock_set_ = Clock::now();
  }
  [[nodiscard]] ClockFigures clock_figures() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    ClockFigures figures = clock_figures_;
    figures.sessions = sessions_.load();
    if (sound_ != nullptr) {
      figures.window = sound_->figures();
    }
    return figures;
  }
  // Our elements living in the copy this story is told to: more than one share it.
  void session_opened() noexcept { ++sessions_; }
  void session_closed() noexcept { --sessions_; }
  void let_clock_follow_sound() FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    clock_follows_sound_ = true;
    speed_ = 1.0;
    last_told_ = 0.0;
  }
  // A new stream starts at `time`: the clock starts again there, stopped, and from now
  // on only set_clock() moves it. Left following the sound, it would jump to the
  // newest sound - at a cast's cold start 5 s ahead - and, never going back, hold the
  // visualizer there until the picture's clock caught up: seconds of the same picture
  // (measured with every visualizer).
  void restart_clock(double time) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    clock_follows_sound_ = false;
    last_told_ = time;
    clock_ = time;
    speed_ = 0.0;
    clock_set_ = Clock::now();
  }

  // `runs_on`: the clock moves it on until it is told again (the preview, told now and then); else
  // it stays as told (a cast's picture, told for each frame: its frames are not made at the clock's
  // pace, and a position that ran on between them stepped back when told - 104 of 1250 reads).
  // `at`: when it was there (a reading told late, or again, runs on from when it was read - told
  // as of now it stepped back each time: 206 of 329 reads in the preview).
  void set_position(double track_seconds, bool runs_on, Clock::time_point at) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    position_ = track_seconds;
    position_runs_on_ = runs_on;
    position_set_ = at;
  }

  // The time in the stream, and in the track, as the copy is to believe them.
  // What the visualiser is told the time is: never earlier than the last answer.
  [[nodiscard]] double now() FOC_EXCLUDES(mutex_) {
    constexpr double kMicrosPerSecond = 1e6;
    const MutexLock lock(mutex_);
    double time = clock_ + (std::chrono::duration<double>(Clock::now() - clock_set_).count() * speed_);
    ++clock_figures_.reads;
    if (time < last_told_) {
      ++clock_figures_.held_back;
      time = last_told_;
    }
    if (clock_figures_.reads > 1) {
      clock_figures_.largest_step_us = std::max(
          clock_figures_.largest_step_us, static_cast<std::uint32_t>((time - last_told_) * kMicrosPerSecond));
    }
    last_told_ = time;
    clock_figures_.last_time = time;
    return time;
  }
  // The time it last told the copy (the stream time its latest drawing was for), and how
  // many times it has been asked: a copy that never asks (a seekbar) draws for no time.
  struct Told {
    double time = 0.0;
    std::uint64_t reads = 0;
  };
  [[nodiscard]] Told last_told() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return Told{.time = last_told_, .reads = clock_figures_.reads};
  }
  [[nodiscard]] double position() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    if (!position_runs_on_) {
      return position_;
    }
    return position_ + std::chrono::duration<double>(Clock::now() - position_set_).count();
  }

  // `frames` frames of sound from `time`, as samples of every channel in turn (or one
  // channel, if the copy asked for that). Returns the rate; fills `channels`.
  std::uint32_t read_sound(double time, double seconds, std::vector<float>& out,
                           std::uint32_t& channels) const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    const bool mono = mono_.load();
    const std::uint32_t rate = sound_ != nullptr ? sound_->sample_rate() : kDefaultRate;
    const auto frames = static_cast<std::size_t>(std::max(1.0, seconds * rate));
    if (sound_ == nullptr) {
      channels = mono ? 1 : 2;
      out.assign(frames * channels, 0.0F);
      return rate;
    }
    channels = mono ? 1 : sound_->channels();
    note_reach(time, time + (static_cast<double>(frames) / rate), rate);
    sound_->read(time, frames, mono, out);
    return rate;
  }

  // The spectrum around `time`: `size` / 2 values for each channel in turn, bin by bin.
  std::uint32_t read_spectrum(double time, std::size_t size, std::vector<float>& out,
                              std::uint32_t& channels) const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    const bool mono = mono_.load();
    const std::uint32_t rate = sound_ != nullptr ? sound_->sample_rate() : kDefaultRate;
    if (sound_ == nullptr) {
      channels = mono ? 1 : 2;
      out.assign((std::max<std::size_t>(size, 2) / 2) * channels, 0.0F);
      return rate;
    }
    channels = mono ? 1 : sound_->channels();
    const double half =
        (static_cast<double>(std::max<std::size_t>(size, 2)) / 2.0) / rate;  // (centred on `time`)
    note_reach(time - half, time + half, rate);
    sound_->spectrum(time, size, mono, out, spectrum_scratch_);
    return rate;
  }

  void set_mono(bool mono) noexcept { mono_.store(mono); }

 private:
  // From when on its sound may still be read: the visualizer's time - the last it was
  // told, or where the clock stands if that is earlier; while the clock follows the
  // sound, where it stands (a copy that never asks the time keeps nothing back) - less
  // how far before its time it reads.
  [[nodiscard]] double wanted_from(Clock::time_point now) const FOC_REQUIRES(mutex_) {
    constexpr double kMicrosPerSecond = 1e6;
    const double standing = clock_ + (std::chrono::duration<double>(now - clock_set_).count() * speed_);
    const double time = clock_follows_sound_ ? standing : std::min(last_told_, standing);
    const double back = clock_figures_.sound_reads == 0
                            ? kGuessBackSeconds
                            : static_cast<double>(clock_figures_.most_reach_back_us) / kMicrosPerSecond;
    return time - back - kBackMarginSeconds;
  }

  // A read of [from, to) against the sound held and the time last told (see ClockFigures).
  void note_reach(double from, double to, std::uint32_t rate) const FOC_REQUIRES(mutex_) {
    const double tolerance = 2.0 / rate;  // (two samples: rounding)
    const auto micros = [](double seconds) {
      constexpr double kMicrosPerSecond = 1e6;
      constexpr double kMostMicros = 4.0e9;
      return static_cast<std::uint32_t>(std::clamp(seconds * kMicrosPerSecond, 0.0, kMostMicros));
    };
    if (to > sound_->end() + tolerance) {
      ++clock_figures_.reads_past_end;
      clock_figures_.most_past_end_us = std::max(clock_figures_.most_past_end_us, micros(to - sound_->end()));
    }
    if (from < sound_->start() - tolerance && sound_->start() > 0.0) {
      ++clock_figures_.reads_before_start;
    }
    clock_figures_.most_reach_us = std::max(clock_figures_.most_reach_us, micros(to - last_told_));
    clock_figures_.most_reach_back_us =
        std::max(clock_figures_.most_reach_back_us, micros(last_told_ - from));
    ++clock_figures_.sound_reads;
  }

 public:
  void set_track(const metadb_handle_ptr& track) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    track_ = track;
  }
  [[nodiscard]] metadb_handle_ptr track() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return track_;
  }

  // Playback listeners the copy registered with us.
  void add_listener(play_callback* listener) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    listeners_.push_back(listener);
  }
  void remove_listener(play_callback* listener) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    std::erase(listeners_, listener);
  }
  [[nodiscard]] std::vector<play_callback*> listeners() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return listeners_;
  }

  // Theme listeners the copy registered with us (StandInUiConfig).
  void add_theme_listener(ui_config_callback* listener) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    theme_listeners_.push_back(listener);
  }
  void remove_theme_listener(ui_config_callback* listener) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    std::erase(theme_listeners_, listener);
  }
  [[nodiscard]] std::vector<ui_config_callback*> theme_listeners() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return theme_listeners_;
  }

  // Now-playing cover listeners the copy registered with us (StandInCover).
  void add_cover_listener(now_playing_album_art_notify* listener) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    cover_listeners_.push_back(listener);
  }
  void remove_cover_listener(now_playing_album_art_notify* listener) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    std::erase(cover_listeners_, listener);
  }
  [[nodiscard]] std::vector<now_playing_album_art_notify*> cover_listeners() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return cover_listeners_;
  }

  // "Call me back on the main thread": kept until the copy's thread comes round.
  void queue_callback(service_ptr_t<main_thread_callback> callback) FOC_EXCLUDES(mutex_) {
    HANDLE waker = nullptr;
    {
      const MutexLock lock(mutex_);
      callbacks_.push_back(std::move(callback));
      waker = waker_;
    }
    if (waker != nullptr) {
      SetEvent(waker);  // the copy's thread sleeps until something is due
    }
  }
  // What wakes the copy's thread (set before it starts).
  void set_waker(HANDLE waker) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    waker_ = waker;
  }
  [[nodiscard]] std::vector<service_ptr_t<main_thread_callback>> take_callbacks() FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return std::exchange(callbacks_, {});
  }

 private:
  mutable Mutex mutex_;
  std::unique_ptr<video::AudioWindow> sound_ FOC_GUARDED_BY(mutex_);
  // A spectrum's working memory, kept: the visualizer asks the same size every frame.
  mutable video::SpectrumScratch spectrum_scratch_ FOC_GUARDED_BY(mutex_);
  double clock_ FOC_GUARDED_BY(mutex_) = 0.0;
  double speed_ FOC_GUARDED_BY(mutex_) = 1.0;
  double last_told_ FOC_GUARDED_BY(mutex_) = 0.0;
  mutable ClockFigures clock_figures_ FOC_GUARDED_BY(mutex_);  // (reads count too)
  std::atomic<std::uint32_t> sessions_{0};
  bool clock_follows_sound_ FOC_GUARDED_BY(mutex_) = true;
  Clock::time_point clock_set_ FOC_GUARDED_BY(mutex_) = Clock::now();
  double position_ FOC_GUARDED_BY(mutex_) = 0.0;
  Clock::time_point position_set_ FOC_GUARDED_BY(mutex_) = Clock::now();
  bool position_runs_on_ FOC_GUARDED_BY(mutex_) = true;
  metadb_handle_ptr track_ FOC_GUARDED_BY(mutex_);
  std::vector<play_callback*> listeners_ FOC_GUARDED_BY(mutex_);
  std::vector<now_playing_album_art_notify*> cover_listeners_ FOC_GUARDED_BY(mutex_);
  std::vector<ui_config_callback*> theme_listeners_ FOC_GUARDED_BY(mutex_);
  HANDLE waker_ FOC_GUARDED_BY(mutex_) = nullptr;
  std::vector<service_ptr_t<main_thread_callback>> callbacks_ FOC_GUARDED_BY(mutex_);
  std::atomic<bool> mono_{false};
};

// ---------------------------------------------------------------------------------
// The stand-in services: what the copy gets when it asks foobar2000 for the few
// things we answer ourselves. They implement the SDK's interfaces, whose shapes this
// project's lint rules would reject.
// NOLINTBEGIN

void put_samples(audio_chunk& chunk, const std::vector<float>& samples, std::uint32_t rate,
                 std::uint32_t channels) {
  const std::size_t frames = channels == 0 ? 0 : samples.size() / channels;
  chunk.set_srate(rate);
  chunk.set_channels(channels);
  chunk.set_data_size(frames * channels);
  audio_sample* data = chunk.get_data();
  for (std::size_t index = 0; index < frames * channels; ++index) {
    data[index] = static_cast<audio_sample>(samples[index]);
  }
  chunk.set_sample_count(frames);
}

class StandInStream : public visualisation_stream_v3 {
 public:
  explicit StandInStream(Story* story FOC_LIFETIMEBOUND) : story_(story) {}
  bool get_absolute_time(double& value) override {
    note_copy_told_time(_ReturnAddress());  // (it draws: frames on demand, see step_rules)
    value = story_->now();
    return true;
  }
  bool get_chunk_absolute(audio_chunk& chunk, double offset, double length) override {
    const MutexLock lock(mutex_);
    std::uint32_t channels = 0;
    const std::uint32_t rate = story_->read_sound(offset, length, samples_, channels);
    put_samples(chunk, samples_, rate, channels);
    let_go_if_huge(samples_);
    return true;
  }
  bool get_spectrum_absolute(audio_chunk& chunk, double offset, unsigned fft_size) override {
    const MutexLock lock(mutex_);
    std::uint32_t channels = 0;
    const std::uint32_t rate = story_->read_spectrum(offset, fft_size, samples_, channels);
    put_samples(chunk, samples_, rate, channels);
    let_go_if_huge(samples_);
    return true;
  }
  void make_fake_chunk_absolute(audio_chunk& chunk, double offset, double length) override {
    get_chunk_absolute(chunk, offset, length);
  }
  void make_fake_spectrum_absolute(audio_chunk& chunk, double offset, unsigned fft_size) override {
    get_spectrum_absolute(chunk, offset, fft_size);
  }
  void request_backlog(double) override {}
  void set_channel_mode(t_uint32 mode) override { story_->set_mono(mode == channel_mode_mono); }
  void chunk_to_spectrum(const audio_chunk& chunk, audio_chunk& spectrum, double centre_offset) override {
    // The spectrum of the sound it was handed.
    const std::size_t frames = chunk.get_sample_count();
    const unsigned channels = chunk.get_channels();
    std::size_t size = 2;
    while (size * 2 <= frames) {
      size *= 2;
    }
    const auto centre = static_cast<std::size_t>(std::max(0.0, centre_offset * chunk.get_srate()));
    const std::size_t first =
        centre > size / 2 ? std::min(centre - size / 2, frames > size ? frames - size : 0) : 0;
    const audio_sample* source = chunk.get_data();
    const MutexLock lock(mutex_);
    std::vector<float>& all = samples_;
    std::vector<float>& one = scratch_.samples;
    std::vector<float>& bins = scratch_.magnitudes;
    all.assign((size / 2) * channels, 0.0F);
    one.resize(size);
    bins.resize(size / 2);
    for (unsigned channel = 0; channel < channels; ++channel) {
      for (std::size_t index = 0; index < size; ++index) {
        const std::size_t frame = first + index;
        one[index] = frame < frames ? static_cast<float>(source[frame * channels + channel]) : 0.0F;
      }
      video::magnitude_spectrum(one, bins, scratch_);
      for (std::size_t bin = 0; bin < bins.size(); ++bin) {
        all[bin * channels + channel] = bins[bin];
      }
    }
    put_samples(spectrum, all, chunk.get_srate(), channels);
    let_go_if_huge(all);
  }

 private:
  // What a visualizer asks for is sized alike frame after frame, so the memory it was
  // answered with is kept for the next answer - unless one ask was far larger than
  // any visualizer makes each frame (seconds of sound): that is given back at once.
  static void let_go_if_huge(std::vector<float>& kept) {
    constexpr std::size_t kMostKept = std::size_t{1} << 18;  // floats: 1 MB
    if (kept.capacity() > kMostKept) {
      std::vector<float>().swap(kept);
    }
  }

  Story* story_;
  // (One visualizer may ask from more than one thread: the answers' memory is shared.)
  Mutex mutex_;
  std::vector<float> samples_;
  video::SpectrumScratch scratch_;
};

class StandInManager : public visualisation_manager {
 public:
  explicit StandInManager(Story* story FOC_LIFETIMEBOUND) : story_(story) {}
  void create_stream(service_ptr_t<visualisation_stream>& out, unsigned) override {
    out = fb2k::service_new<StandInStream>(story_);
  }

 private:
  Story* story_;
};

// Playback events: the copy should hear about our stream, not about the player.
class StandInPlayCallbacks : public play_callback_manager_v2 {
 public:
  explicit StandInPlayCallbacks(Story* story FOC_LIFETIMEBOUND) : story_(story) {}
  void register_callback(play_callback* callback, unsigned, bool) override { story_->add_listener(callback); }
  void unregister_callback(play_callback* callback) override { story_->remove_listener(callback); }
  void set_callback_merit(play_callback*, fb2k::callback_merit_t) override {}

 private:
  Story* story_;
};

// The now-playing cover as foobar2000 loaded it, for every copy: followed once, on
// foobar2000's main thread (CoverFollows, below), and handed to each copy's listeners on
// the copy's own thread. The real service is main-thread only - MilkDrop 2's window,
// closing on the copy's thread, unregistered from it and foobar2000 bug-checked
// (2026-12-05, 12-06, and twice 12-07: Apply with its size changed restarted the stream).
// The stories of the copies loaded now: what foobar2000 tells on its main thread (a cover,
// a theme change) is passed to each copy as a callback run on the copy's own thread.
class CopyStories {
 public:
  static CopyStories& instance() {
    static CopyStories stories;
    return stories;
  }
  void follow(Story* story) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    stories_.push_back(story);
  }
  void unfollow(Story* story) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    std::erase(stories_, story);
  }
  // Each copy is given the callback `make(story)` makes, to run on its thread.
  template <typename Make>
  void tell(const Make& make) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    for (Story* story : stories_) {
      story->queue_callback(make(story));
    }
  }

 private:
  Mutex mutex_;
  std::vector<Story*> stories_ FOC_GUARDED_BY(mutex_);
};

class NowPlayingCover {
 public:
  static NowPlayingCover& instance() {
    static NowPlayingCover cover;
    return cover;
  }
  [[nodiscard]] album_art_data::ptr get() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return cover_;
  }
  // A new cover (foobar2000's main thread): each copy is told on its own thread.
  void set(album_art_data::ptr cover) FOC_EXCLUDES(mutex_);

 private:
  mutable Mutex mutex_;
  album_art_data::ptr cover_ FOC_GUARDED_BY(mutex_);
};

// Run on a copy's thread (its "main thread"): the cover now, to the copy's listeners.
class TellCover : public main_thread_callback {
 public:
  explicit TellCover(Story* story FOC_LIFETIMEBOUND) : story_(story) {}
  void callback_run() override {
    const album_art_data::ptr cover = NowPlayingCover::instance().get();
    for (now_playing_album_art_notify* listener : story_->cover_listeners()) {
      listener->on_album_art(cover);
    }
  }

 private:
  Story* story_;
};

void NowPlayingCover::set(album_art_data::ptr cover) {
  {
    const MutexLock lock(mutex_);
    cover_ = std::move(cover);
  }
  CopyStories::instance().tell([](Story* story) { return fb2k::service_new<TellCover>(story); });
}

// Run on a copy's thread: the theme's accent (colours) or fonts changed, to the copy's listeners.
class TellTheme : public main_thread_callback {
 public:
  TellTheme(Story* story FOC_LIFETIMEBOUND, bool colours) : story_(story), colours_(colours) {}
  void callback_run() override {
    for (ui_config_callback* listener : story_->theme_listeners()) {
      if (colours_) {
        listener->ui_colors_changed();
      } else {
        listener->ui_fonts_changed();
      }
    }
  }

 private:
  Story* story_;
  bool colours_;
};

void tell_copies_theme(bool colours) {
  CopyStories::instance().tell(
      [colours](Story* story) { return fb2k::service_new<TellTheme>(story, colours); });
}

// foobar2000's colours and fonts, for the copy: the cast layout's colours (as its host gives
// them; dark), the theme's fonts as last read, change callbacks kept with us. The real service
// is main-thread only (Default UI's built-in visualizers reach it).
class StandInUiConfig : public ui_config_manager_v2 {
 public:
  explicit StandInUiConfig(Story* story FOC_LIFETIMEBOUND) : story_(story) {}
  void add_callback(ui_config_callback* listener) override { story_->add_theme_listener(listener); }
  void remove_callback(ui_config_callback* listener) override { story_->remove_theme_listener(listener); }
  bool query_color(const GUID& what, t_ui_color& out) override { return layout_color(what, out); }
  t_ui_font query_font(const GUID& what) override { return layout_font(what); }
  void notify_system_theme_changed() override {}

 private:
  Story* story_;
};

// Modeless dialogs, for the copy: its windows are hidden - nobody types into them - and the
// real service is main-thread only. Taken and forgotten.
class StandInModeless : public modeless_dialog_manager {
 public:
  void add(HWND) override {}
  void remove(HWND) override {}
};

// The now-playing cover, for the copy: registering and unregistering stay with us.
class StandInCover : public now_playing_album_art_notify_manager_v2 {
 public:
  explicit StandInCover(Story* story FOC_LIFETIMEBOUND) : story_(story) {}
  void add(now_playing_album_art_notify* listener) override { story_->add_cover_listener(listener); }
  void remove(now_playing_album_art_notify* listener) override { story_->remove_cover_listener(listener); }
  album_art_data::ptr current() override { return NowPlayingCover::instance().get(); }
  info_t current_v2() override {
    info_t info;
    info.data = NowPlayingCover::instance().get();
    return info;
  }

 private:
  Story* story_;
};

// foobar2000's own service, followed for the copies: from its start (its main thread) to its end.
class CoverFollows : public initquit {
 public:
  void on_init() override {
    set_layout_theme_listener(&tell_copies_theme);
    if (now_playing_album_art_notify_manager::tryGet(manager_)) {
      NowPlayingCover::instance().set(manager_->current());
      listener_ =
          manager_->add([](album_art_data::ptr cover) { NowPlayingCover::instance().set(std::move(cover)); });
    }
  }
  void on_quit() override {
    set_layout_theme_listener(nullptr);
    if (manager_.is_valid() && listener_ != nullptr) {
      manager_->remove(listener_);
    }
    listener_ = nullptr;
    manager_.release();
  }

 private:
  now_playing_album_art_notify_manager::ptr manager_;
  now_playing_album_art_notify* listener_ = nullptr;
};
initquit_factory_t<CoverFollows> g_cover_follows;

// Playback state: what our stream is doing - playing, at our clock.
class StandInPlayback : public playback_control_v4 {
 public:
  explicit StandInPlayback(Story* story FOC_LIFETIMEBOUND) : story_(story) {}
  bool get_now_playing(metadb_handle_ptr& out) override {
    out = story_->track();
    return out.is_valid();
  }
  void start(t_track_command, bool) override {}
  void stop() override {}
  bool is_playing() override { return true; }
  bool is_paused() override { return false; }
  void pause(bool) override {}
  bool get_stop_after_current() override { return false; }
  void set_stop_after_current(bool) override {}
  void set_volume(float) override {}
  float get_volume() override { return 0.0F; }
  void volume_up() override {}
  void volume_down() override {}
  void volume_mute_toggle() override {}
  void playback_seek(double) override {}
  void playback_seek_delta(double) override {}
  bool playback_can_seek() override { return false; }
  double playback_get_position() override { return story_->position(); }
  bool playback_format_title(titleformat_hook*, pfc::string_base& out,
                             const service_ptr_t<class titleformat_object>&, titleformat_text_filter*,
                             t_display_level) override {
    out.reset();
    return false;
  }
  float get_volume_step() override { return 1.0F; }
  bool custom_volume_is_active() override { return false; }
  int custom_volume_get() override { return 0; }
  void custom_volume_set(int) override {}
  int custom_volume_min() override { return 0; }
  int custom_volume_max() override { return 0; }
  void restart() override {}
  service_ptr_t<class volume_control> get_volume_interface() override { return nullptr; }

 private:
  Story* story_;
};

// The media library: "there is none". A visualiser has no business with it, and the
// real one may only be used from foobar2000's main thread.
class StandInLibrary : public library_manager_v6 {
 public:
  bool is_item_in_library(const metadb_handle_ptr&) override { return false; }
  bool is_item_addable(const metadb_handle_ptr&) override { return false; }
  bool is_path_addable(const char*) override { return false; }
  bool get_relative_path(const metadb_handle_ptr&, pfc::string_base&) override { return false; }
  void enum_items(enum_callback&) override {}
  void add_items(const pfc::list_base_const_t<metadb_handle_ptr>&) override {}
  void remove_items(const pfc::list_base_const_t<metadb_handle_ptr>&) override {}
  void add_items_async(const pfc::list_base_const_t<metadb_handle_ptr>&) override {}
  void on_files_deleted_sorted(const pfc::list_base_const_t<const char*>&) override {}
  void get_all_items(pfc::list_base_t<metadb_handle_ptr>& out) override { out.remove_all(); }
  bool is_library_enabled() override { return false; }
  void show_preferences() override {}
  void rescan() override {}
  void check_dead_entries(const pfc::list_base_t<metadb_handle_ptr>&) override {}
  bool is_rescan_running() override { return false; }
  void rescan_async(fb2k::hwnd_t, completion_notify_ptr) override {}
  void check_dead_entries_async(const pfc::list_base_const_t<metadb_handle_ptr>&, fb2k::hwnd_t,
                                completion_notify_ptr) override {}
  bool get_new_file_pattern_tracks(pfc::string_base&, pfc::string_base&) override { return false; }
  bool get_new_file_pattern_images(pfc::string_base&, pfc::string_base&) override { return false; }
  void register_callback(library_callback_dynamic*) override {}
  void unregister_callback(library_callback_dynamic*) override {}
  void register_callback_v2(library_callback_v2_dynamic*) override {}
  void unregister_callback_v2(library_callback_v2_dynamic*) override {}
  bool is_initialized() override { return true; }
  size_t library_status(const GUID&, size_t, void*, size_t) override { return 0; }
  void set_callback_merit(library_callback_v2_dynamic*, fb2k::callback_merit_t) override {}
};

// DSP settings: "no DSPs". The real service is main-thread only.
class StandInDsp : public dsp_config_manager_v3 {
 public:
  void get_core_settings(dsp_chain_config& out) override { out.remove_all(); }
  void set_core_settings(const dsp_chain_config&) override {}
  bool configure_popup(dsp_chain_config&, fb2k::hwnd_t, const char*) override { return false; }
  fb2k::hwnd_t configure_embedded(const dsp_chain_config&, fb2k::hwnd_t, unsigned, bool) override {
    return nullptr;
  }
  void configure_embedded_retrieve(fb2k::hwnd_t, dsp_chain_config&) override {}
  void configure_embedded_change(fb2k::hwnd_t, const dsp_chain_config&) override {}
  size_t get_preset_count() override { return 0; }
  void get_preset_name(size_t, pfc::string_base& out) override { out.reset(); }
  void get_preset_data(size_t, dsp_chain_config& out) override { out.remove_all(); }
  void select_preset(size_t) override {}
  size_t get_selected_preset() override { return 0; }
  service_ptr acquire_live_edit_scope() override { return nullptr; }
  bool test_live_edit_scope() override { return false; }
};

// foobar2000's user interface, for the copy: the real one, except that it is always
// "visible". A visualizer may stop drawing while foobar2000 is minimized; the cast
// must not.
class StandInUiControl : public ui_control_v2 {
 public:
  explicit StandInUiControl(ui_control::ptr real) : real_(std::move(real)) {
    real_->service_query_t(real_v2_);
  }
  bool is_visible() override { return true; }
  void activate() override { real_->activate(); }
  void hide() override { real_->hide(); }
  fb2k::hicon_t get_main_icon() override { return real_->get_main_icon(); }
  fb2k::hicon_t load_main_icon(unsigned width, unsigned height) override {
    return real_->load_main_icon(width, height);
  }
  void show_preferences(const GUID& page) override { real_->show_preferences(page); }
  bool override_status_text_create(service_ptr_t<ui_status_text_override>& out) override {
    return real_->override_status_text_create(out);
  }
  void register_status_host(fb2k::hwnd_t window, ui_status_host::ptr host) override {
    if (real_v2_.is_valid()) {
      real_v2_->register_status_host(window, host);
    }
  }
  void unregister_status_host(fb2k::hwnd_t window) override {
    if (real_v2_.is_valid()) {
      real_v2_->unregister_status_host(window);
    }
  }

 private:
  ui_control::ptr real_;
  ui_control_v2::ptr real_v2_;
};

// "Call me back on the main thread": the copy's main thread is ours.
class StandInMainThreadCallbacks : public main_thread_callback_manager {
 public:
  explicit StandInMainThreadCallbacks(Story* story FOC_LIFETIMEBOUND) : story_(story) {}
  void add_callback(service_ptr_t<main_thread_callback> callback) override {
    story_->queue_callback(callback);
  }

 private:
  Story* story_;
};

// What the copy sees as foobar2000.
// The module whose code implements `object` (its first word points into that code).
HMODULE module_of(const void* object) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  const void* const code = *reinterpret_cast<const void* const*>(object);
  HMODULE module = nullptr;
  if (GetModuleHandleExW(
          GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          static_cast<LPCWSTR>(code), &module) == 0) {
    return nullptr;
  }
  return module;
}

std::string utf8(const std::wstring& text);  // (below)

class HostApi : public foobar2000_api {
 public:
  HostApi(foobar2000_api* real FOC_LIFETIMEBOUND, DWORD thread, Story* story,
          HWND main_window FOC_LIFETIMEBOUND, HMODULE original FOC_LIFETIMEBOUND)
      : real_(real), thread_(thread), original_(original) {
    manager_ = fb2k::service_new<StandInManager>(story);
    play_callbacks_ = fb2k::service_new<StandInPlayCallbacks>(story);
    playback_ = fb2k::service_new<StandInPlayback>(story);
    library_ = fb2k::service_new<StandInLibrary>();
    dsp_ = fb2k::service_new<StandInDsp>();
    playlists_ = fb2k::service_new<StandInPlaylists>();
    callbacks_ = fb2k::service_new<StandInMainThreadCallbacks>(story);
    cover_ = fb2k::service_new<StandInCover>(story);
    ui_config_ = fb2k::service_new<StandInUiConfig>(story);
    modeless_ = fb2k::service_new<StandInModeless>();
    main_window_ = main_window;
    ui_control::ptr real_ui;
    if (ui_control::tryGet(real_ui)) {
      ui_ = fb2k::service_new<StandInUiControl>(real_ui);
    }
  }
  void set_client(foobar2000_client* client) { client_ = client; }

  service_class_ref service_enum_find_class(const GUID& guid) FOC_LIFETIMEBOUND override {
    const MutexLock lock(mutex_);
    for (Entry& entry : classes_) {
      if (entry.guid == guid) {
        return &entry;
      }
    }
    classes_.push_back(Entry{.guid = guid,
                             .real = real_->service_enum_find_class(guid),
                             .stand_in = stand_in_for(guid),
                             .local = {},
                             .kept = {},
                             .filtered = false});
    Entry& entry = classes_.back();
    if (client_ != nullptr) {
      // What the copy itself offers of this kind: its own, not the original's.
      for (service_factory_base* factory = client_->get_service_list(); factory != nullptr;
           factory = factory->__internal__next) {
        if (factory->get_class_guid() == guid) {
          entry.local.push_back(factory);
        }
      }
    }
    // Reached in foobar2000 itself (no stand-in of ours, none of the copy's own): said once a
    // kind - a main-thread-only service called on the copy's thread makes foobar2000
    // bug-check (MilkDrop 2's copy, closed on its thread, 2026-12-05).
    if (entry.stand_in.is_empty() && entry.local.empty() && entry.real != nullptr) {
      std::array<wchar_t, kGuidText> text{};
      StringFromGUID2(guid, text.data(), static_cast<int>(text.size()));
      std::array<wchar_t, MAX_PATH> path{};
      GetModuleFileNameW(original_, path.data(), static_cast<DWORD>(path.size()));
      VideoBoard::instance().add_event("Visualizer copy of " +
                                       utf8(std::filesystem::path(path.data()).filename().wstring()) +
                                       " reaches foobar2000's own " + utf8(text.data()));
    }
    // Of a kind the copy offers itself, foobar2000's list also holds the installed
    // original's: the copy would see the same service twice (and a component asking
    // for its one service of a kind fails: "Service duplicated"). Those are left out.
    if (!entry.local.empty() && original_ != nullptr) {
      entry.filtered = true;
      const t_size count = real_->service_enum_get_count(entry.real);
      for (t_size index = 0; index < count; ++index) {
        service_ptr_t<service_base> instance;
        if (real_->service_enum_create(instance, entry.real, index) && instance.is_valid() &&
            module_of(instance.get_ptr()) == original_) {
          continue;
        }
        entry.kept.push_back(index);
      }
    }
    return &entry;
  }
  t_size service_enum_get_count(service_class_ref reference) override {
    const Entry& entry = *static_cast<const Entry*>(reference);
    if (entry.stand_in.is_valid()) {
      return 1;
    }
    const t_size real_count = entry.filtered ? entry.kept.size() : real_->service_enum_get_count(entry.real);
    return real_count + entry.local.size();
  }
  bool service_enum_create(service_ptr_t<service_base>& out, service_class_ref reference,
                           t_size index) override {
    const Entry& entry = *static_cast<const Entry*>(reference);
    if (entry.stand_in.is_valid()) {
      out = entry.stand_in;
      return true;
    }
    const t_size real_count = entry.filtered ? entry.kept.size() : real_->service_enum_get_count(entry.real);
    if (index < real_count) {
      return real_->service_enum_create(out, entry.real, entry.filtered ? entry.kept.at(index) : index);
    }
    if (index - real_count < entry.local.size()) {
      entry.local[index - real_count]->instance_create(out);
      return true;
    }
    return false;
  }
  // The copy's own main window: hidden, never minimized (see LoadedCopy::load).
  fb2k::hwnd_t get_main_window() override {
    return main_window_ != nullptr ? main_window_ : real_->get_main_window();
  }
  // For the copy, "the main thread" is the thread it runs on.
  bool assert_main_thread() override { return GetCurrentThreadId() == thread_; }
  bool is_main_thread() override { return GetCurrentThreadId() == thread_; }
  bool is_shutting_down() override { return real_->is_shutting_down(); }
  const char* get_profile_path() override { return real_->get_profile_path(); }
  bool is_initializing() override { return false; }
  bool is_portable_mode_enabled() override { return real_->is_portable_mode_enabled(); }
  bool is_quiet_mode_enabled() override { return real_->is_quiet_mode_enabled(); }

 private:
  struct Entry {
    GUID guid;
    service_class_ref real;
    service_ptr_t<service_base> stand_in;  // ours, for the kinds we answer
    std::vector<service_factory_base*> local;
    std::vector<t_size> kept;  // with `filtered`: the indexes in foobar2000's list that count
    bool filtered = false;
  };
  service_ptr_t<service_base> stand_in_for(const GUID& guid) const {
    if (guid == visualisation_manager::class_guid) {
      return manager_;
    }
    if (guid == play_callback_manager::class_guid) {
      return play_callbacks_;
    }
    if (guid == playback_control::class_guid) {
      return playback_;
    }
    if (guid == library_manager::class_guid) {
      return library_;
    }
    if (guid == dsp_config_manager::class_guid) {
      return dsp_;
    }
    if (guid == playlist_manager::class_guid) {
      return playlists_;  // main-thread only: "there are none"
    }
    if (guid == main_thread_callback_manager::class_guid) {
      return callbacks_;
    }
    if (guid == now_playing_album_art_notify_manager::class_guid ||
        guid == now_playing_album_art_notify_manager_v2::class_guid) {
      return cover_;
    }
    if (guid == ui_config_manager::class_guid || guid == ui_config_manager_v2::class_guid) {
      return ui_config_;
    }
    if (guid == modeless_dialog_manager::class_guid) {
      return modeless_;
    }
    if (guid == ui_control::class_guid && ui_.is_valid()) {
      return ui_;
    }
    return nullptr;
  }

  foobar2000_api* real_;
  DWORD thread_;
  HMODULE original_;  // the installed component the copy was made from
  foobar2000_client* client_ = nullptr;
  Mutex mutex_;
  std::deque<Entry> classes_;  // a deque: entries never move, and their addresses are the references
  service_ptr_t<service_base> manager_;
  service_ptr_t<service_base> play_callbacks_;
  service_ptr_t<service_base> playback_;
  service_ptr_t<service_base> library_;
  service_ptr_t<service_base> dsp_;
  service_ptr_t<service_base> playlists_;
  service_ptr_t<service_base> callbacks_;
  service_ptr_t<service_base> cover_;
  service_ptr_t<service_base> ui_config_;
  service_ptr_t<service_base> modeless_;
  service_ptr_t<service_base> ui_;
  HWND main_window_ = nullptr;
};

using GetInterface = foobar2000_client* (*)(foobar2000_api*, HINSTANCE);

// The settings the installed original keeps in memory - the older kind (cfg_var), which
// foobar2000 hands a component at its start (set_config) and takes back to save them
// (get_config). A copy was never given them: it drew with its defaults while the original
// drew with the user's (the built-in Spectrum without its frequency labels, its bands
// linear - the user, 2026-12-05: "it was the split brain config thing"). Read on
// foobar2000's main thread, where they are changed (a read from elsewhere could meet a
// string half written). Empty if the answer takes longer than `most`, or `stop()` says to
// give up meanwhile (looked at every 20 ms: a main thread waiting for this copy to end is
// never held longer than that), or the original has none.
template <typename Stop>
std::vector<std::byte> settings_of(HMODULE original, std::chrono::milliseconds most, Stop stop) {
  // The entry every component exports (as load() finds the copy's: through a plain pointer).
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  void* const entry = reinterpret_cast<void*>(GetProcAddress(original, "foobar2000_get_interface"));
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  const auto get_interface = reinterpret_cast<GetInterface>(entry);
  if (get_interface == nullptr) {
    return {};
  }
  struct Asked {
    Mutex mutex;
    std::vector<std::byte> bytes FOC_GUARDED_BY(mutex);
    bool answered FOC_GUARDED_BY(mutex) = false;
  };
  const auto asked = std::make_shared<Asked>();
  fb2k::inMainThread([asked, get_interface, original] {
    std::vector<std::byte> bytes;
    try {
      // (Its entry again: it sets what foobar2000 set it to, and hands back the same.)
      foobar2000_client* const client = get_interface(g_foobar2000_api, original);
      stream_writer_buffer_simple out;
      client->get_config(&out, fb2k::noAbort);
      const auto written = std::as_bytes(std::span(out.m_buffer.get_ptr(), out.m_buffer.get_size()));
      bytes.assign(written.begin(), written.end());
    } catch (const std::exception&) {
      bytes.clear();
    }
    const MutexLock lock(asked->mutex);
    asked->bytes = std::move(bytes);
    asked->answered = true;
  });
  constexpr std::chrono::milliseconds kSlice{20};
  for (auto waited = std::chrono::milliseconds{0}; waited < most && !stop(); waited += kSlice) {
    {
      const MutexLock lock(asked->mutex);
      if (asked->answered) {
        return std::move(asked->bytes);
      }
    }
    Sleep(static_cast<DWORD>(kSlice.count()));
  }
  return {};
}

// Every service of one kind that the copy itself registered.
template <typename Service, typename Visit>
void for_each_of_the_copy(foobar2000_client* client, Visit visit) {
  for (service_factory_base* factory = client->get_service_list(); factory != nullptr;
       factory = factory->__internal__next) {
    if (factory->get_class_guid() != Service::class_guid) {
      continue;
    }
    service_ptr_t<service_base> made;
    factory->instance_create(made);
    service_ptr_t<Service> service;
    if (made.is_valid() && made->service_query_t(service)) {
      visit(service);
    }
  }
}

// What foobar2000 does for a component at start-up, done for the copy: the start-up
// stages are announced and its start-up routines run. Not for a component that is a
// whole user interface: its start-up would begin far more than a visualiser.
void start_up(foobar2000_client* client) {
  bool whole_interface = false;
  for_each_of_the_copy<user_interface>(
      client, [&whole_interface](const service_ptr_t<user_interface>&) { whole_interface = true; });
  if (whole_interface) {
    return;
  }
  const auto announce = [client](t_uint32 stage) {
    for_each_of_the_copy<init_stage_callback>(
        client,
        [stage](const service_ptr_t<init_stage_callback>& listener) { listener->on_init_stage(stage); });
  };
  announce(init_stages::before_config_read);
  announce(init_stages::after_config_read);
  announce(init_stages::before_library_init);
  for_each_of_the_copy<initquit>(client, [](const service_ptr_t<initquit>& routine) { routine->on_init(); });
  announce(init_stages::before_ui_init);
  announce(init_stages::after_ui_init);
  announce(init_stages::after_library_init);
}

service_ptr_t<ui_element> element_of_the_copy(foobar2000_client* client, const GUID& which) {
  service_ptr_t<ui_element> found;
  for_each_of_the_copy<ui_element>(client, [&found, &which](const service_ptr_t<ui_element>& element) {
    if (found.is_empty() && element->get_guid() == which) {
      found = element;
    }
  });
  return found;
}

void tell_track(foobar2000_client* client, Story& story, const metadb_handle_ptr& track) {
  story.set_track(track);
  if (track.is_empty()) {
    return;
  }
  for_each_of_the_copy<play_callback_static>(
      client, [&track](const service_ptr_t<play_callback_static>& listener) {
        listener->on_playback_starting(playback_control::track_command_play, false);
        listener->on_playback_new_track(track);
      });
  for (play_callback* listener : story.listeners()) {
    listener->on_playback_starting(playback_control::track_command_play, false);
    listener->on_playback_new_track(track);
  }
}

// The component file an installed element comes from: the module its code is in.
std::wstring component_file_of(const GUID& which) {
  service_ptr_t<ui_element> element;
  if (!ui_element::g_find(element, which)) {
    return {};
  }
  // An object's first word points into the module that implements it.
  void* const code = *reinterpret_cast<void**>(element.get_ptr());
  HMODULE module = nullptr;
  if (GetModuleHandleExW(
          GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          static_cast<LPCWSTR>(code), &module) == 0) {
    return {};
  }
  std::wstring path(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0) {
      return {};
    }
    if (length < path.size()) {
      path.resize(length);
      return path;
    }
    path.resize(path.size() * 2);
  }
}

std::string utf8(const std::wstring& text) {
  return pfc::stringcvt::string_utf8_from_wide(text.c_str()).get_ptr();
}

// NOLINTEND

// ---------------------------------------------------------------------------------

// Deletes the copies earlier runs left in the temporary folder. One still in use (by
// this run or another foobar2000) cannot be deleted, and stays.
constexpr std::wstring_view kCopyPrefix = L"foc-vis-copy-";

// The process a copy's file was made by (its name: foc-vis-copy-<process>-<serial>.dll), or 0.
DWORD maker_of(std::wstring_view name) noexcept {
  if (!name.starts_with(kCopyPrefix)) {
    return 0;
  }
  name.remove_prefix(kCopyPrefix.size());
  constexpr DWORD kTen = 10;
  DWORD process = 0;
  for (const wchar_t digit : name) {
    if (digit < L'0' || digit > L'9') {
      return digit == L'-' ? process : 0;
    }
    process = (process * kTen) + static_cast<DWORD>(digit - L'0');
  }
  return 0;
}

// Whether `process` is still running (as far as can be told: one that cannot be asked counts as running).
bool running(DWORD process) noexcept {
  HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process);
  if (handle == nullptr) {
    return GetLastError() == ERROR_ACCESS_DENIED;
  }
  DWORD code = 0;
  const bool alive = GetExitCodeProcess(handle, &code) == 0 || code == STILL_ACTIVE;
  CloseHandle(handle);
  return alive;
}

// The copies left by processes that have ended. Only theirs: a running one's copy may be made and not
// loaded yet (two hosts starting at once lost one that way, 2026-12-17), and its loaded ones are in use.
void remove_old_copies(const std::wstring& folder) {
  WIN32_FIND_DATAW found{};
  HANDLE search = FindFirstFileW((folder + std::wstring(kCopyPrefix) + L"*.dll").c_str(), &found);
  if (search == INVALID_HANDLE_VALUE) {
    return;
  }
  for (bool more = true; more; more = FindNextFileW(search, &found) != 0) {
    const DWORD maker = maker_of(static_cast<const wchar_t*>(found.cFileName));
    if (maker == 0 || maker == GetCurrentProcessId() || running(maker)) {
      continue;
    }
    DeleteFileW((folder + static_cast<const wchar_t*>(found.cFileName)).c_str());
  }
  FindClose(search);
}

// Something that lives on a copy's thread: its element and window.
class OnCopyThread {
 public:
  OnCopyThread() = default;
  virtual ~OnCopyThread() = default;
  OnCopyThread(const OnCopyThread&) = delete;
  OnCopyThread& operator=(const OnCopyThread&) = delete;
  OnCopyThread(OnCopyThread&&) = delete;
  OnCopyThread& operator=(OnCopyThread&&) = delete;
  virtual void picture() = 0;  // time to take one
  // Frames on demand: if a picture has been asked for since this was last called, what
  // the visualizer draws on is set going now.
  virtual void draw_if_asked() = 0;
  virtual void close() = 0;
  // When picture() next has something to do; max(): only when woken.
  [[nodiscard]] virtual Clock::time_point next_due() const = 0;
};

// One component, loaded a second time from a temporary file, with the thread it runs on.
void register_host_window_class();

class LoadedCopy {
 public:
  // `settings`: what its first element is hosted at (noted for the crash guard before it loads).
  LoadedCopy(std::wstring original, std::string settings) : original_(std::move(original)) {
    {
      const MutexLock lock(mutex_);
      note_ = std::move(settings);
    }
    story_.set_waker(wake_);
    CopyStories::instance().follow(&story_);
    thread_ = std::thread([this] { run(); });
  }
  ~LoadedCopy() {
    CopyStories::instance().unfollow(&story_);
    quit();
  }
  LoadedCopy(const LoadedCopy&) = delete;
  LoadedCopy& operator=(const LoadedCopy&) = delete;
  LoadedCopy(LoadedCopy&&) = delete;
  LoadedCopy& operator=(LoadedCopy&&) = delete;

  [[nodiscard]] Story& story() noexcept FOC_LIFETIMEBOUND { return story_; }
  // The counters the copy times its own motion by; null until it is loaded (or if they
  // could not be had). Any thread.
  [[nodiscard]] CopyClock* clock() const noexcept { return clock_.load(); }

  // Runs `task` on the copy's thread, after it has loaded.
  void post(std::function<void()> task) FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      if (quitting_) {
        return;
      }
      tasks_.push_back(std::move(task));
    }
    SetEvent(wake_);
  }

  // Ends the thread, taking down whatever lives on it. The component stays loaded:
  // unloading code that other threads may still be inside is not safe.
  void quit() FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      quitting_ = true;
    }
    SetEvent(wake_);
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  // Wakes its thread (it sleeps until something is due).
  void wake() const noexcept { SetEvent(wake_); }

  // The settings its next element is hosted at, noted for the crash guard (visualizer_guard.h)
  // on its thread, before the tasks posted after this: the note is written through to the disk,
  // a millisecond or more - never on the thread that asks (the preview's is foobar2000's UI
  // thread).
  void note_settings(std::string settings) FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      note_ = std::move(settings);
    }
    SetEvent(wake_);
  }

  // For use on the copy's thread only.
  [[nodiscard]] foobar2000_client* client() const noexcept { return client_; }
  [[nodiscard]] const std::string& problem() const noexcept FOC_LIFETIMEBOUND { return problem_; }
  void add(std::shared_ptr<OnCopyThread> resident) { residents_.push_back(std::move(resident)); }
  void remove(const std::shared_ptr<OnCopyThread>& resident) { std::erase(residents_, resident); }

 private:
  void load() {
    static std::atomic<unsigned> serial{0};
    std::wstring folder(MAX_PATH + 1, L'\0');
    folder.resize(GetTempPathW(static_cast<DWORD>(folder.size()), folder.data()));
    const std::wstring copy = folder + std::wstring(kCopyPrefix) + std::to_wstring(GetCurrentProcessId()) +
                              L"-" + std::to_wstring(serial.fetch_add(1)) + L".dll";
    remove_old_copies(folder);
    // Noted on disk first: if the copy takes foobar2000 down, the next start knows whose it was.
    visualizer_guard::note_copy(copy, original_);
    if (CopyFileW(original_.c_str(), copy.c_str(), FALSE) == 0) {
      problem_ = "The visualizer's component could not be copied.";
      return;
    }
    HMODULE module = LoadLibraryW(copy.c_str());
    if (module == nullptr) {
      problem_ = "The copy of the visualizer's component could not be loaded.";
      return;
    }
    // Before any of its code runs: its windows' questions and swap chains come to us.
    // The copy's main window: what it believes is foobar2000's. Hidden like the
    // hosted windows, and never minimized, whatever foobar2000's own window does.
    register_host_window_class();
    main_window_ = CreateWindowExW(kHostedStyle, kHostWindowClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr,
                                   nullptr, core_api::get_my_instance(), nullptr);
    if (main_window_ != nullptr) {
      BOOL cloak = TRUE;
      DwmSetWindowAttribute(main_window_, DWMWA_CLOAK, &cloak, sizeof(cloak));
      ShowWindow(main_window_, SW_SHOWNOACTIVATE);
    }
    watch_copy_graphics(module, main_window_);
    watch_copy_reads(module);
    clock_.store(watch_copy_time(module));
    if (clock_.load() == nullptr) {
      // Every clock taken (they last as long as foobar2000): this copy keeps Windows' time. Said on
      // the Video page and in the Console, where it would be looked for.
      const std::string said = std::format(
          "Visualizer copy of {}: no clock of its own left ({} copies loaded since foobar2000 started). Its "
          "motion follows the computer's clock, not the sound's, and can be uneven on the TV; restart "
          "foobar2000 to give it one.",
          utf8(std::filesystem::path(original_).filename().wstring()), kCopyClocks);
      VideoBoard::instance().add_event(said);
      log(LogLevel::Warning, "{}", said);
    }
    // The entry every component exports.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    void* const entry = reinterpret_cast<void*>(GetProcAddress(module, "foobar2000_get_interface"));
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const auto get_interface = reinterpret_cast<GetInterface>(entry);
    if (get_interface == nullptr) {
      problem_ = "The visualizer's component is not a foobar2000 component.";
      return;
    }
    api_ = std::make_unique<HostApi>(g_foobar2000_api, GetCurrentThreadId(), &story_, main_window_,
                                     GetModuleHandleW(original_.c_str()));
    try {
      foobar2000_client* client = get_interface(api_.get(), module);
      api_->set_client(client);
      // The original's settings, as foobar2000 gives a component its own at its start.
      constexpr std::chrono::milliseconds kSettingsWait{500};
      const std::vector<std::byte> settings =
          settings_of(GetModuleHandleW(original_.c_str()), kSettingsWait, [this] {
            const MutexLock lock(mutex_);
            return quitting_;
          });
      if (!settings.empty()) {
        stream_reader_memblock_ref given(settings.data(), settings.size());
        client->set_config(&given, fb2k::noAbort);
      }
      VideoBoard::instance().add_event(
          std::format("Visualizer copy: given the original's settings ({} bytes)", settings.size()));
      // Where the component is installed, not the copy: what it keeps beside itself
      // (projectM's presets, for one) is found there.
      client->set_library_path(utf8(original_).c_str(), "foc-vis-copy");
      client->services_init(true);
      start_up(client);
      client_ = client;
    } catch (const std::exception& error) {
      problem_ = std::string("The copy of the visualizer's component failed to start: ") + error.what();
    }
  }

  void run() {
    name_this_thread(L"foo_out_chromecast: visualizer copy");
    // Below the player's own threads, as the picture's are: a visualizer drawn for the
    // cast never takes a processor from the user interface.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    note_pending();  // (before any of its code runs)
    const Clock::time_point loading = Clock::now();
    load();
    VideoBoard::instance().add_event(
        "Visualizer copy of " + utf8(std::filesystem::path(original_).filename().wstring()) + " loaded in " +
        std::to_string(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - loading).count()) +
        " ms" + (problem_.empty() ? std::string() : " (" + problem_ + ")"));
    for (;;) {
      // Until a message, a task, a callback - or the next thing its residents have due.
      MsgWaitForMultipleObjects(1, &wake_, FALSE, wait_ms(), QS_ALLINPUT);
      // The tasks are taken into a list kept for it, and the list they were posted to
      // handed back empty: the two take turns, neither freed nor asked for again.
      running_.clear();
      bool quitting = false;
      std::string note;
      {
        const MutexLock lock(mutex_);
        running_.swap(tasks_);
        quitting = quitting_;
        note = std::exchange(note_, {});  // (taken with the tasks: noted before those posted after it)
      }
      if (!note.empty()) {
        visualizer_guard::note_settings(original_, note);
      }
      for (const std::function<void()>& task : running_) {
        task();
      }
      if (quitting) {
        break;
      }
      run_callbacks();
      draw_if_asked();
      // Messages until the queue is empty - or, once one has been handled, until a
      // picture is due: a visualizer that asks to be painted again from its own painting
      // (projectM) never lets the queue empty, and nothing would be taken or run.
      const Clock::time_point due = soonest_due();
      MSG message{};
      while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
        draw_if_asked();
        if (Clock::now() >= due) {
          break;
        }
      }
      // (From a copy of the list - kept, so not made anew each time round: a resident
      // may leave in what it does.)
      calling_.assign(residents_.begin(), residents_.end());
      for (const std::shared_ptr<OnCopyThread>& resident : calling_) {
        resident->picture();  // each decides whether one is due
      }
      calling_.clear();
    }
    for (const std::shared_ptr<OnCopyThread>& resident : std::exchange(residents_, {})) {
      resident->close();
    }
  }

  // The settings noted before it loaded, to the crash guard.
  void note_pending() FOC_EXCLUDES(mutex_) {
    std::string settings;
    {
      const MutexLock lock(mutex_);
      settings = std::exchange(note_, {});
    }
    if (!settings.empty()) {
      visualizer_guard::note_settings(original_, settings);
    }
  }

  // Frames on demand: a picture has been asked of a resident (which wakes this thread,
  // or finds it back from the visualizer's drawing, where it was held). The timers its
  // visualizer draws on fire now - left to Windows they would come when their time is
  // up, a frame's time later.
  void draw_if_asked() {
    // (Residents come and go in tasks, never while one of them is called.)
    for (const std::shared_ptr<OnCopyThread>& resident : residents_) {
      resident->draw_if_asked();
    }
  }

  // The soonest of its residents' next tasks (max: none).
  [[nodiscard]] Clock::time_point soonest_due() const {
    Clock::time_point soonest = Clock::time_point::max();
    for (const std::shared_ptr<OnCopyThread>& resident : residents_) {
      soonest = std::min(soonest, resident->next_due());
    }
    return soonest;
  }

  // How long the thread may sleep: until the soonest of its residents' next tasks.
  [[nodiscard]] DWORD wait_ms() const {
    const Clock::time_point soonest = soonest_due();
    if (soonest == Clock::time_point::max()) {
      return INFINITE;
    }
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(soonest - Clock::now()).count();
    return static_cast<DWORD>(std::clamp<long long>(left, 0, kLongestSleepMs));
  }

  // The calls the copy asked to have made "on the main thread".
  void run_callbacks() {
    for (const service_ptr_t<main_thread_callback>& callback : story_.take_callbacks()) {
      try {
        callback->callback_run();
      } catch (const std::exception&) {
        continue;  // its own affair; the next one still runs
      }
    }
  }

  std::wstring original_;
  Story story_;
  HANDLE wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  Mutex mutex_;
  std::vector<std::function<void()>> tasks_ FOC_GUARDED_BY(mutex_);
  bool quitting_ FOC_GUARDED_BY(mutex_) = false;
  std::string note_ FOC_GUARDED_BY(mutex_);  // settings to note (note_settings); empty: none
  std::atomic<CopyClock*> clock_{nullptr};   // set once, as the copy is loaded
  // The copy's thread only:
  std::unique_ptr<HostApi> api_;
  HWND main_window_ = nullptr;  // the copy's stand-in for foobar2000's main window
  foobar2000_client* client_ = nullptr;
  std::string problem_;
  std::vector<std::shared_ptr<OnCopyThread>> residents_;
  std::vector<std::shared_ptr<OnCopyThread>> calling_;  // residents_ as it was when their pictures were asked
  std::vector<std::function<void()>> running_;          // the tasks being run
  std::thread thread_;                                  // last: it uses everything above
};

// The copies loaded so far, by the component file they were made from, each had by one
// host at a time. Two hosts at once (the cast and the preview drawing as the cast will)
// get a copy each: one copy tells one story - its sound, its clock - and two hosts
// feeding it from their own clocks threw each other's sound away at every feed (found
// 2026-12-05: the cast's Spectrogram empty, reading up to 12.7 s from the time it was
// told), besides sharing the visualizer's own globals. A copy given back is taken again
// by the next host, so there are only ever as many as were in use at once. Never unloaded.
class Copies {
 public:
  static Copies& instance() {
    static Copies copies;
    return copies;
  }
  // A copy of `component` no other host has: one given back, or one loaded now. `settings`: what
  // its element is hosted at (noted for the crash guard on the copy's thread).
  LoadedCopy* take(const std::wstring& component, const std::string& settings) FOC_LIFETIMEBOUND
      FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    if (closed_) {
      return nullptr;
    }
    std::vector<Kept>& kept = copies_[component];
    for (Kept& one : kept) {
      if (!one.taken) {
        one.taken = true;
        one.copy->note_settings(settings);
        return one.copy.get();
      }
    }
    kept.push_back(Kept{.copy = std::make_unique<LoadedCopy>(component, settings), .taken = true});
    if (kept.size() > 1) {
      VideoBoard::instance().add_event(
          std::format("Visualizer: {} copies of {} (one for each host at once: the cast's, the preview's)",
                      kept.size(), utf8(std::filesystem::path(component).filename().wstring())));
    }
    return kept.back().copy.get();
  }
  // `copy`'s host is done with it (its session's close is posted to it already).
  void give_back(const LoadedCopy* copy) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    for (auto& [name, kept] : copies_) {
      for (Kept& one : kept) {
        if (one.copy.get() == copy) {
          one.taken = false;
        }
      }
    }
  }
  void close() FOC_EXCLUDES(mutex_) {
    std::vector<LoadedCopy*> all;
    {
      const MutexLock lock(mutex_);
      closed_ = true;
      for (const auto& [name, kept] : copies_) {
        for (const Kept& one : kept) {
          all.push_back(one.copy.get());
        }
      }
    }
    for (LoadedCopy* copy : all) {
      copy->quit();
    }
  }

 private:
  struct Kept {
    std::unique_ptr<LoadedCopy> copy;
    bool taken = false;  // a host has it
  };
  Mutex mutex_;
  std::map<std::wstring, std::vector<Kept>> copies_ FOC_GUARDED_BY(mutex_);
  bool closed_ FOC_GUARDED_BY(mutex_) = false;
};

void register_host_window_class() {
  static const ATOM registered = [] {
    WNDCLASSEXW description{};
    description.cbSize = sizeof(description);
    description.lpfnWndProc = DefWindowProcW;
    description.hInstance = core_api::get_my_instance();
    description.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    description.lpszClassName = kHostWindowClass;
    return RegisterClassExW(&description);
  }();
  (void)registered;
}

}  // namespace

// One element hosted in a copy: its hidden window, the element, and its pictures.
class VisualiserHost::Session : public OnCopyThread,
                                public PictureSink,
                                public std::enable_shared_from_this<Session> {
 public:
  Session(LoadedCopy* copy FOC_LIFETIMEBOUND, const GUID& which, int width, int height,
          int pictures_per_second, std::vector<std::byte> settings)
      : copy_(copy),
        which_(which),
        width_(width),
        height_(height),
        picture_every_(video::FrameTiming(static_cast<std::uint32_t>(std::max(pictures_per_second, 1)))
                           .frame_duration()),
        settings_(std::move(settings)) {}

  [[nodiscard]] LoadedCopy* copy() const noexcept { return copy_; }
  [[nodiscard]] State state() const noexcept { return state_.load(); }
  [[nodiscard]] std::string problem() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return problem_;
  }
  // Hands over the newest picture if it is newer than `after`. The pixels change hands
  // (out's old ones are kept for a later picture): nothing is copied.
  [[nodiscard]] bool latest(std::uint64_t after, HostedFrame& out) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    if (frame_.number <= after) {
      return false;
    }
    std::swap(out.pixels, frame_.pixels);
    out.width = frame_.width;
    out.height = frame_.height;
    out.number = frame_.number;
    out.read_micros = frame_.read_micros;
    out.distinct = frame_.distinct;
    out.shared = frame_.shared;
    out.finished = frame_.finished;
    out.drawn_at = frame_.drawn_at;
    return true;
  }

  void share_on_card(std::optional<std::uint64_t> card) noexcept { shared_card_.store(card.value_or(0)); }

  [[nodiscard]] std::optional<std::uint64_t> shared_card() const override {
    const std::uint64_t card = shared_card_.load();
    return card == 0 ? std::nullopt : std::optional<std::uint64_t>(card);
  }

  // A picture left on the graphics card: nothing is copied. It counts as new (it is not
  // compared with the one before, which would mean reading it back).
  void take_shared(const video::SharedPicture& picture, Clock::time_point started) override
      FOC_EXCLUDES(mutex_) {
    const Clock::time_point now = Clock::now();
    last_presented_.store(now.time_since_epoch().count());
    const auto read_micros = static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now - started).count());
    const std::optional<double> drawn_at = drawn_for();
    const MutexLock lock(mutex_);
    frame_.shared = picture;
    frame_.finished = started;
    frame_.drawn_at = drawn_at;
    frame_.width = static_cast<int>(picture.ring->width);
    frame_.height = static_cast<int>(picture.ring->height);
    ++frame_.number;
    ++frame_.distinct;
    frame_.read_micros = read_micros;
    pictured_.notify_all();
  }

  // Waits for a picture newer than `after` that was drawn for the stream time `time` or
  // later (or by a visualizer that never asks the time), until `deadline` at most.
  // Declined at once when the visualizer will not draw for the latest ask (unanswerable):
  // the frame repeats now, not after the wait.
  [[nodiscard]] Answer wait_drawn(std::uint64_t after, double time, Clock::time_point deadline)
      FOC_EXCLUDES(mutex_) {
    MutexLock lock(mutex_);
    const auto drawn = [&]() FOC_REQUIRES(mutex_) {
      return video::step_rules::answers(frame_.number, after, frame_.drawn_at.has_value(),
                                        frame_.drawn_at.value_or(0.0), time);
    };
    while (!drawn()) {
      if (ask_number_ != 0 && unanswerable_ == ask_number_) {
        return Answer::Declined;
      }
      if (!pictured_.wait_until(lock, deadline)) {
        return drawn() ? Answer::Drawn : Answer::None;
      }
    }
    return Answer::Drawn;
  }

  // Frames on demand: the visualizer will not draw for ask number `ask` (copy_graphics).
  void unanswerable(std::uint64_t ask) override FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    unanswerable_ = ask;
    pictured_.notify_all();
  }

  // The number of the newest picture.
  [[nodiscard]] std::uint64_t newest() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return frame_.number;
  }

  // Frames on demand, from any thread (a window not made yet, or made again, simply is
  // not stepped until the next ask): one picture is wanted now / no more of that.
  void ask() {
    asking_.store(true);
    if (HWND window = published_window_.load(); window != nullptr) {
      set_picture_stepped(window, true);
      const std::uint64_t number = ask_picture(window);
      const MutexLock lock(mutex_);
      ask_number_ = number;
    }
    // A visualizer that draws on a timer of its window: fired by the copy's thread, as
    // soon as it is back from whatever it is doing (draw_if_asked). One that has no such
    // timer (it draws on a thread of its own) is looked at again only now and then: its
    // copy's thread is not woken for every frame for nothing.
    constexpr std::uint32_t kLookAgainEvery = 64;
    if (untimed_.load() < kUntimedFor || asks_.fetch_add(1) % kLookAgainEvery == 0) {
      asked_.store(true);
      copy_->wake();
    }
  }
  void draw_if_asked() override {
    if (asked_.exchange(false) && window_ != nullptr) {
      untimed_.store(fire_frame_timers(window_) != 0 ? 0 : std::min(untimed_.load() + 1, kUntimedFor));
    }
  }
  void end_asking() {
    asking_.store(false);
    if (HWND window = published_window_.load(); window != nullptr) {
      set_picture_stepped(window, false);
    }
  }

  // On the copy's thread: makes the window and the element.
  void open() {
    const Clock::time_point opening = Clock::now();
    make_element();
    life_stages::took(life_stages::Part::HostWindow, life_stages::Way::SetUp,
                      std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - opening));
    VideoBoard::instance().add_event(
        "Visualizer element started in " +
        std::to_string(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - opening).count()) +
        " ms");
  }

  void make_element() {
    if (copy_->client() == nullptr) {
      fail(copy_->problem().empty() ? "The visualizer's component could not be started." : copy_->problem());
      return;
    }
    try {
      const service_ptr_t<ui_element> element = element_of_the_copy(copy_->client(), which_);
      if (element.is_empty()) {
        fail("The visualizer was not found in the copy of its component.");
        return;
      }
      register_host_window_class();
      // Transparent: a visualizer that checks whether other windows cover its own (the
      // Spectrum Analyzer does) passes over such windows, so our hosted windows never
      // cover one another.
      window_ = CreateWindowExW(kHostedStyle, kHostWindowClass, L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, width_,
                                height_, nullptr, nullptr, core_api::get_my_instance(), nullptr);
      if (window_ == nullptr) {
        fail("The hidden window for the visualizer could not be made.");
        return;
      }
      // Cloaked: Windows composes it as usual, and never shows it.
      BOOL cloak = TRUE;
      DwmSetWindowAttribute(window_, DWMWA_CLOAK, &cloak, sizeof(cloak));
      ShowWindow(window_, SW_SHOWNOACTIVATE);
      // Before the visualizer exists: its first questions about its window are
      // answered as they will be from then on.
      set_picture_sink(window_, static_cast<std::uint32_t>(width_), static_cast<std::uint32_t>(height_), this,
                       std::chrono::duration_cast<std::chrono::microseconds>(picture_every_));
      published_window_.store(window_);
      ui_element_config::ptr settings = element->get_default_configuration();
      if (!settings_.empty()) {
        settings = ui_element_config::g_create(which_, settings_.data(), settings_.size());
      }
      callback_ = fb2k::service_new<Callback>(&receiver_);
      instance_ = element->instantiate(window_, settings, callback_);
      if (instance_.is_empty()) {
        fail("The visualizer did not start.");
        return;
      }
      SetWindowPos(instance_->get_wnd(), nullptr, 0, 0, width_, height_,
                   SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
      // (The canvas a window is read into is made at the first read: a visualizer that
      // presents on the card never needs it - 17.6 MB committed at every start before.)
      started_.store(Clock::now().time_since_epoch().count());
      state_.store(State::Running);
    } catch (const std::exception& error) {
      fail(std::string("The visualizer failed to start: ") + error.what());
    }
  }

  // On the copy's thread: reads the window's picture.
  // A picture the visualiser presented, taken on its drawing thread (copy_graphics.h).
  void take(const std::byte* pixels, std::uint32_t pitch, std::uint32_t width, std::uint32_t height,
            bool red_first, Clock::time_point finished, Clock::time_point started) override {
    last_presented_.store(Clock::now().time_since_epoch().count());
    store(pixels, pitch, width, height, red_first, finished, started);
  }

  // Its graphics device is gone: the element is made again (on the copy's thread).
  void lost() override {
    remake_wanted_.store(true);
    copy_->wake();
  }

  [[nodiscard]] GUID which() const noexcept { return which_; }
  // One picture's time at the rate this session was started with.
  [[nodiscard]] std::chrono::microseconds picture_every() const noexcept { return picture_every_; }

  // On the copy's thread: the element's settings as the user has just changed them in
  // the preview's instance of it.
  void take_settings(std::vector<std::byte> settings) {
    settings_ = std::move(settings);
    if (instance_.is_empty()) {
      return;
    }
    try {
      instance_->set_configuration(ui_element_config::g_create(which_, settings_.data(), settings_.size()));
      VideoBoard::instance().add_event("Visualizer: its settings changed; the cast's follows");
    } catch (const std::exception&) {
      VideoBoard::instance().add_event("Visualizer: it did not take the changed settings");
    }
  }

  // Nothing is being cast: no pictures are wanted (on the copy's thread).
  void set_idle(bool idle) {
    idle_.store(idle);
    if (window_ != nullptr) {
      set_picture_idle(window_, idle);
    }
  }
  // From any thread, at once: the window's visualizer is told. (A visualizer that draws
  // on the copy's own thread is held there while idle - up to 5 s: a task for that
  // thread would wait behind the very hold it is to end. Measured with projectM.)
  void tell_idle(bool idle) {
    if (HWND window = published_window_.load(); window != nullptr) {
      set_picture_idle(window, idle);
    }
  }

  // From any thread: the window is published when made and withdrawn when it goes; a
  // On the copy's thread: draws at this size from now (draw_scale.h). The window and the
  // element's take the size - the visualizer hears of it as of any resize (WM_SIZE) and
  // draws on at it - and its pictures are looked for at it. A window made again later
  // (lost()) is made at it too.
  void resize(int width, int height) {
    if (width == width_ && height == height_) {
      return;
    }
    width_ = width;
    height_ = height;
    drop_canvas();
    if (window_ == nullptr) {
      return;
    }
    set_picture_size(window_, static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
    SetWindowPos(window_, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    try {
      if (instance_.is_valid()) {
        SetWindowPos(instance_->get_wnd(), nullptr, 0, 0, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
      }
    } catch (const std::exception& error) {
      // (An element that throws from get_wnd: its window keeps its size, the host's did not.)
      VideoBoard::instance().add_event(std::string("Visualizer: its element was not resized (") +
                                       error.what() + ")");
    }
  }

  // On the copy's thread: the element's window painted again (see VisualiserHost::nudge).
  void nudge() {
    try {
      if (instance_.is_valid()) {
        InvalidateRect(instance_->get_wnd(), nullptr, FALSE);
      }
    } catch (const std::exception&) {
      instance_.detach();  // (as close() does: one that throws is let go without asking again)
    }
  }

  // window replaced meanwhile simply finds no sink.
  void set_due(Clock::time_point due) {
    if (HWND window = published_window_.load(); window != nullptr) {
      set_picture_due(window, due);
    }
  }

  [[nodiscard]] Clock::time_point next_due() const override {
    if (remake_wanted_.load()) {
      return last_remade_ + kRemakeAtMost;
    }
    if (idle_.load() || state_.load() != State::Running) {
      return Clock::time_point::max();
    }
    // While it presents, the window is not read: due when presents stop coming (or, never
    // presented yet, once it has had as long to start).
    return std::max(next_picture_, last_present_or_start() + kPresentsCount);
  }

  // On the copy's thread: reads the window's picture - only while the visualiser
  // presents nothing that can be taken where it is finished.
  void picture() override {
    constexpr UINT kWholeContent = 2;  // PW_RENDERFULLCONTENT: also what the graphics card drew
    if (remake_wanted_.load() && Clock::now() - last_remade_ >= kRemakeAtMost) {
      remake_wanted_.store(false);
      last_remade_ = Clock::now();
      close();
      open();
      set_idle(idle_.load());  // the new window idles as the old one did
      return;
    }
    if (idle_.load()) {
      return;  // nothing is being cast
    }
    if (state_.load() != State::Running || Clock::now() < next_picture_) {
      return;
    }
    const Clock::time_point started = Clock::now();
    next_picture_ = started + picture_every_;
    if (started - last_present_or_start() < kPresentsCount) {
      return;
    }
    // Frames on demand: what the window shows is for no ask in particular - read only
    // from a visualizer that has never presented anything.
    if (asking_.load() && last_presented_.load() != 0) {
      return;
    }
    if (memory_ == nullptr) {
      make_canvas();  // the first window read
    }
    if (memory_ == nullptr || bits_ == nullptr || PrintWindow(window_, memory_, kWholeContent) == 0) {
      return;
    }
    // A slow read (it can take 100 ms and more) must not take all of the copy's time:
    // the next one waits at least as long as this one took.
    next_picture_ = std::max(next_picture_, Clock::now() + (Clock::now() - started));
    note_window_read();
    store(static_cast<const std::byte*>(bits_), static_cast<std::uint32_t>(width_) * sizeof(std::uint32_t),
          static_cast<std::uint32_t>(width_), static_cast<std::uint32_t>(height_), false,
          started,  // what the window showed as the read began
          started);
  }

  // On the copy's thread: takes everything down.
  void close() override {
    const life_stages::Timed timed(life_stages::Part::HostWindow, life_stages::Way::LetGo);
    if (window_ != nullptr) {
      published_window_.store(nullptr);
      set_picture_sink(window_, 0, 0, nullptr);  // before anything it draws into goes
    }
    try {
      if (instance_.is_valid()) {
        HWND window = instance_->get_wnd();
        if (window != nullptr && IsWindow(window) != 0) {
          DestroyWindow(window);
        }
        instance_.release();
      }
    } catch (const std::exception&) {
      instance_.detach();  // it would not go quietly: let go of it without asking again
    }
    if (window_ != nullptr) {
      forget_pictures_of(window_);  // (the visualizer is gone: nothing draws for it now)
    }
    if (callback_.is_valid()) {
      callback_->orphan();
      callback_.release();
    }
    drop_canvas();
    if (window_ != nullptr) {
      DestroyWindow(window_);
      window_ = nullptr;
    }
    if (state_.load() != State::Failed) {
      state_.store(State::Idle);
    }
  }

 private:
  using Receiver = LayoutColours;
  using Callback = ui_element_instance_callback_impl<ui_element_instance_callback_receiver>;
  // Presents that came this recently mean the window need not be read.
  static constexpr std::chrono::milliseconds kPresentsCount{250};

  // When it last presented, or - never yet - when it started.
  [[nodiscard]] Clock::time_point last_present_or_start() const noexcept {
    const Clock::rep presented = last_presented_.load();
    return Clock::time_point(Clock::duration(presented != 0 ? presented : started_.load()));
  }
  std::atomic<Clock::rep> started_{0};  // when the visualizer element was started (open)
  static constexpr std::chrono::seconds kRemakeAtMost{5};

  // Keeps a picture as the latest: blue first, top row first; counts it, and whether it
  // differs from the one before (a checksum over a sample of its pixels).
  // A finished picture: copied into the spare buffer (no lock held meanwhile, so the
  // pipeline is never kept waiting by the copy), which then becomes the newest.
  // The stream time the visualizer's latest drawing was for: its clock's last answer.
  // The stream time the visualizer's latest drawing was for: its clock's last answer, if
  // it asked since the picture before (none for one that never asks, such as a seekbar).
  [[nodiscard]] std::optional<double> drawn_for() {
    if (copy_ == nullptr) {
      return std::nullopt;
    }
    const Story::Told told = copy_->story().last_told();
    if (reads_seen_.exchange(told.reads) == told.reads) {
      return std::nullopt;
    }
    return told.time;
  }

  void store(const std::byte* pixels, std::uint32_t pitch, std::uint32_t width, std::uint32_t height,
             bool red_first, Clock::time_point finished, Clock::time_point started)
      FOC_EXCLUDES(mutex_, filling_) {
    constexpr std::size_t kSampleEvery = 7;
    constexpr std::uint32_t kMix = 31;
    constexpr std::uint32_t kRedBlue = 0x00FF00FFU;
    constexpr std::uint32_t kGreenAlpha = 0xFF00FF00U;
    constexpr unsigned kRedToBlue = 16;
    const std::size_t count = static_cast<std::size_t>(width) * height;
    const MutexLock filling(filling_);
    spare_.resize(count);
    for (std::uint32_t row = 0; row < height; ++row) {
      // Rows lie `pitch` bytes apart.
      // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic)
      const std::byte* source = pixels + (static_cast<std::size_t>(row) * pitch);
      // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
      std::memcpy(&spare_.at(static_cast<std::size_t>(row) * width), source,
                  static_cast<std::size_t>(width) * sizeof(std::uint32_t));
    }
    moved::add(moved::Stage::PictureCopy, count * sizeof(std::uint32_t));
    if (red_first) {
      for (std::uint32_t& pixel : spare_) {
        const std::uint32_t swapped = ((pixel & kRedBlue) >> kRedToBlue) | ((pixel << kRedToBlue) & kRedBlue);
        pixel = (pixel & kGreenAlpha) | swapped;
      }
    }
    std::uint32_t sum = 0;
    for (std::size_t index = 0; index < count; index += kSampleEvery) {
      sum = (sum * kMix) + spare_[index];
    }
    const auto read_micros = static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count());
    const std::optional<double> drawn_at = drawn_for();
    const MutexLock lock(mutex_);
    std::swap(spare_, frame_.pixels);
    frame_.shared.reset();
    frame_.finished = finished;
    frame_.drawn_at = drawn_at;
    frame_.width = static_cast<int>(width);
    frame_.height = static_cast<int>(height);
    ++frame_.number;
    if (sum != last_sum_) {
      last_sum_ = sum;
      ++frame_.distinct;
    }
    frame_.read_micros = read_micros;
    pictured_.notify_all();
  }

  void fail(std::string why) FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      problem_ = std::move(why);
    }
    state_.store(State::Failed);
  }

  // The bitmap the window's picture is read into: gone (made again, at the window's size,
  // at the next read).
  void drop_canvas() {
    if (memory_ != nullptr) {
      SelectObject(memory_, previous_);
      DeleteDC(memory_);
      memory_ = nullptr;
    }
    if (bitmap_ != nullptr) {
      DeleteObject(bitmap_);
      bitmap_ = nullptr;
      bits_ = nullptr;
    }
  }

  // The bitmap the window's picture is read into: 32-bit, top row first.
  void make_canvas() {
    constexpr WORD kBitsPerPixel = 32;
    BITMAPINFO description{};
    description.bmiHeader.biSize = sizeof(description.bmiHeader);
    description.bmiHeader.biWidth = width_;
    description.bmiHeader.biHeight = -height_;
    description.bmiHeader.biPlanes = 1;
    description.bmiHeader.biBitCount = kBitsPerPixel;
    description.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(nullptr);
    memory_ = CreateCompatibleDC(screen);
    bitmap_ = CreateDIBSection(screen, &description, DIB_RGB_COLORS, &bits_, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (memory_ != nullptr && bitmap_ != nullptr) {
      previous_ = SelectObject(memory_, bitmap_);
    }
  }

  LoadedCopy* copy_;
  resources::Counted<resources::Kind::Session> counted_;
  GUID which_;
  int width_;
  int height_;
  std::chrono::microseconds picture_every_;
  Clock::time_point next_picture_ = Clock::now();  // the copy's thread only
  std::vector<std::byte> settings_;
  std::atomic<State> state_{State::Starting};
  mutable Mutex mutex_;
  CondVar pictured_;  // a new picture is in frame_
  std::string problem_ FOC_GUARDED_BY(mutex_);
  HostedFrame frame_ FOC_GUARDED_BY(mutex_);
  // The buffer the next picture is copied into; one picture is copied at a time.
  Mutex filling_;
  std::vector<std::uint32_t> spare_ FOC_GUARDED_BY(filling_);
  std::uint32_t last_sum_ FOC_GUARDED_BY(mutex_) = 0;
  std::uint64_t ask_number_ FOC_GUARDED_BY(mutex_) = 0;    // frames on demand: the latest ask's number
  std::uint64_t unanswerable_ FOC_GUARDED_BY(mutex_) = 0;  // and the last one it would not draw for
  // When a presented picture was last taken (steady clock ticks): while they come, the
  // window is not read.
  std::atomic<Clock::rep> last_presented_{0};
  std::atomic<std::uint64_t> reads_seen_{0};   // the clock's reads as of the picture before
  std::atomic<std::uint64_t> shared_card_{0};  // video::card_id; 0: pictures in memory
  std::atomic<bool> remake_wanted_{false};
  std::atomic<bool> idle_{false};
  std::atomic<bool> asking_{false};  // frames on demand (ask() since end_asking())
  std::atomic<bool> asked_{false};   // an ask whose timers have not been fired yet
  // How many asks in a row found no timer to fire (up to kUntimedFor), and asks counted.
  static constexpr std::uint32_t kUntimedFor = 8;
  std::atomic<std::uint32_t> untimed_{0};
  std::atomic<std::uint32_t> asks_{0};
  Clock::time_point last_remade_;  // the copy's thread only
  // The copy's thread only:
  HWND window_ = nullptr;
  std::atomic<HWND> published_window_{nullptr};  // window_, for set_due from other threads
  Receiver receiver_;
  service_ptr_t<Callback> callback_;
  ui_element_instance_ptr instance_;
  HDC memory_ = nullptr;
  HBITMAP bitmap_ = nullptr;
  HGDIOBJ previous_ = nullptr;
  void* bits_ = nullptr;
};

VisualiserHost::VisualiserHost() = default;
VisualiserHost::~VisualiserHost() {
  try {
    stop();
  } catch (const std::exception&) {
    session_.reset();  // it could not even be asked to stop: let go of it
  }
}

namespace {

// Visualizers with a frame-rate limit of their own in their settings (JSON), and its key: the cast's
// copy of their settings has it raised to the cast's rate where lower (own_limit.h).
struct OwnLimit {
  GUID element;
  std::string_view key;
};
constexpr std::array kOwnLimits{
    // The Spectrum Analyzer (foo_vis_spectrum_analyzer): its Refresh rate limit.
    OwnLimit{.element = {0x3247c894, 0xe585, 0x4025, {0xa8, 0x66, 0xc7, 0xd4, 0x93, 0x3f, 0xb2, 0xe3}},
             .key = "refreshRateLimit"},
};

}  // namespace

std::vector<std::byte> VisualiserHost::settings_for_cast(const GUID& which) {
  std::vector<std::byte> settings;
  const std::string key = video_settings::element_settings_key(which);
  const fb2k::memBlockRef stored = fb2k::configStore::get()->getConfigBlob(key.c_str());
  if (!stored.is_valid() || stored->size() == 0) {
    return settings;
  }
  const std::span<const std::byte> bytes(static_cast<const std::byte*>(stored->data()), stored->size());
  settings.assign(bytes.begin(), bytes.end());
  if (cast_rate_ == 0) {
    return settings;
  }
  for (const OwnLimit& limit : kOwnLimits) {
    if (limit.element == which) {
      if (const std::optional<std::uint32_t> was =
              video::raise_top_level_number(settings, limit.key, cast_rate_);
          was) {
        raised_from_ = was;
      }
    }
  }
  return settings;
}

void VisualiserHost::start(const GUID& which, int width, int height, int pictures_per_second,
                           std::uint32_t cast_rate) {
  stop();
  cast_rate_ = cast_rate;
  raised_from_.reset();
  refused_.clear();
  const std::wstring component = component_file_of(which);
  // One that crashed foobar2000 twice hosted at these settings (at this version of it and of
  // us) is not hosted at them; the settings are noted before it is (a crash counts there) - on
  // the copy's thread (LoadedCopy::note_settings).
  const std::string hosted_at = std::format("{}x{} {}/s", width, height, pictures_per_second);
  if (const std::optional<std::string> why =
          component.empty() ? std::nullopt : visualizer_guard::blocked(component, hosted_at);
      why) {
    refused_ = *why;
    return;
  }
  LoadedCopy* copy = component.empty() ? nullptr : Copies::instance().take(component, hosted_at);
  if (copy == nullptr) {
    return;
  }
  // The settings last kept for this element (by the preview, through its own menu).
  std::vector<std::byte> settings = settings_for_cast(which);
  copy->story().let_clock_follow_sound();
  FullSpeed::begin();
  session_ = std::make_shared<Session>(copy, which, width, height, pictures_per_second, std::move(settings));
  session_->share_on_card(shared_card_);
  copy->story().session_opened();
  copy->post([session = session_] {
    session->open();
    session->copy()->add(session);
  });
}

void VisualiserHost::stop() {
  if (session_ == nullptr) {
    return;
  }
  end_steps();
  session_->copy()->story().session_closed();
  session_->copy()->post([session = session_] {
    session->close();
    session->copy()->remove(session);
  });
  Copies::instance().give_back(session_->copy());  // (the next to take it is posted after the close)
  session_.reset();
  if (!std::exchange(idle_, false)) {
    FullSpeed::end();  // (an idle host gave full speed back already)
  }
}

VisualiserHost::State VisualiserHost::state() const {
  if (session_ == nullptr) {
    return refused_.empty() ? State::Idle : State::Failed;
  }
  return session_->state();
}

std::string VisualiserHost::problem() const {
  return session_ == nullptr ? refused_ : session_->problem();
}

void VisualiserHost::feed(std::span<const float> interleaved, std::uint32_t sample_rate,
                          std::uint32_t channels, double time) {
  if (session_ != nullptr && sample_rate != 0 && channels != 0) {
    session_->copy()->story().give_sound(interleaved, sample_rate, channels, time);
  }
}

void VisualiserHost::set_track(const metadb_handle_ptr& track) {
  if (session_ == nullptr) {
    return;
  }
  session_->copy()->post([session = session_, track] {
    if (session->copy()->client() != nullptr) {
      tell_track(session->copy()->client(), session->copy()->story(), track);
    }
  });
}

void VisualiserHost::set_clock(double time, double speed) {
  if (session_ != nullptr) {
    session_->copy()->story().set_clock(time, speed,
                                        std::chrono::duration<double>(session_->picture_every()).count());
  }
  // Faster than real time (catching up): pictures taken, and drawn, that much faster.
  set_picture_speed(speed);
}

std::uint64_t VisualiserHost::step(double time) {
  if (session_ == nullptr) {
    return 0;
  }
  stepping_ = true;
  const std::uint64_t before = session_->newest();
  session_->copy()->story().step_clock(time);
  if (CopyClock* clock = session_->copy()->clock(); clock != nullptr) {
    clock->step(time, std::chrono::duration<double>(session_->picture_every()).count());
  }
  session_->ask();  // last: what is drawn for the ask finds the clocks set
  return before;
}

VisualiserHost::Answer VisualiserHost::wait_picture(std::uint64_t after, double time,
                                                    std::chrono::milliseconds at_most) const {
  return session_ == nullptr ? Answer::None
                             : session_->wait_drawn(after, time, std::chrono::steady_clock::now() + at_most);
}

void VisualiserHost::end_steps() {
  if (session_ == nullptr || !std::exchange(stepping_, false)) {
    return;
  }
  session_->end_asking();
  if (CopyClock* clock = session_->copy()->clock(); clock != nullptr) {
    clock->run();
  }
}

ClockFigures VisualiserHost::clock_figures() const {
  return session_ == nullptr ? ClockFigures{} : session_->copy()->story().clock_figures();
}

void VisualiserHost::restart_clock(double time) {
  if (session_ != nullptr) {
    session_->copy()->story().restart_clock(time);
  }
}

void VisualiserHost::set_position(double track_seconds, bool runs_on,
                                  std::chrono::steady_clock::time_point at) {
  if (session_ != nullptr) {
    session_->copy()->story().set_position(track_seconds, runs_on, at);
  }
}

void VisualiserHost::resize(int width, int height) {
  if (session_ == nullptr) {
    return;
  }
  session_->copy()->post([session = session_, width, height] { session->resize(width, height); });
}

void VisualiserHost::nudge() {
  if (session_ == nullptr) {
    return;
  }
  session_->copy()->post([session = session_] { session->nudge(); });
}

void VisualiserHost::set_idle(bool idle) {
  if (session_ == nullptr || idle == idle_) {
    return;
  }
  idle_ = idle;
  // Idle: no full speed and no 1 ms timers for nothing; back at once when it ends.
  if (idle) {
    FullSpeed::end();
  } else {
    FullSpeed::begin();
  }
  session_->tell_idle(idle);
  session_->copy()->post([session = session_, idle] { session->set_idle(idle); });
}

void VisualiserHost::set_due(std::chrono::steady_clock::time_point due) {
  if (session_ != nullptr) {
    session_->set_due(due);
  }
}

std::atomic<std::uint64_t>& video_settings::element_settings_revision() noexcept {
  static std::atomic<std::uint64_t> revision{0};
  return revision;
}

void VisualiserHost::reload_settings() {
  if (session_ == nullptr) {
    return;
  }
  std::vector<std::byte> settings = settings_for_cast(session_->which());
  if (settings.empty()) {
    return;
  }
  session_->copy()->post([session = session_, kept = std::move(settings)]() mutable {
    session->take_settings(std::move(kept));
  });
}

void VisualiserHost::share_on_card(std::optional<std::uint64_t> card) {
  shared_card_ = card;
  if (session_ != nullptr) {
    session_->share_on_card(card);
  }
}

bool VisualiserHost::latest(std::uint64_t after, HostedFrame& out) const {
  return session_ != nullptr && session_->latest(after, out);
}

void shut_down_visualiser_hosts() {
  Copies::instance().close();
  release_copy_graphics();  // the copies' threads have ended; the driver's still run
}

namespace {

// NOLINTBEGIN
class HostsQuit : public initquit {
 public:
  void on_init() override {}
  void on_quit() override { shut_down_visualiser_hosts(); }
};
initquit_factory_t<HostsQuit> g_hosts_quit;
// NOLINTEND

}  // namespace

}  // namespace foc
