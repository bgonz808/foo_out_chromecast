// The foobar2000 output: one instance per playback session on one Cast device.
//
// foobar2000 pushes decoded audio at an output; a Cast device pulls a URL. This
// class bridges the two:
//
//   foobar2000 --write()--> PcmStream --HTTP--> device        (audio)
//   foobar2000 --pause/flush/...--> CastSession --TLS--> device   (control)
//
// Every method foobar2000 calls here must return immediately, so nothing below
// waits on the network: audio goes into a ring buffer and control requests are
// recorded as desired state for the session's worker to carry out.
#include <SDK/foobar2000.h>

#include <SDK/output.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>

#include "core/cast/device_levels.h"
#include "core/cast/media_messages.h"
#include "core/cast_session.h"
#include "core/delay_histogram.h"
#include "core/diagnostics/stream_log.h"
#include "core/diagnostics/waste.h"
#include "core/log.h"
#include "core/pcm_stream.h"
#include "core/stream_server.h"
#include "core/sync.h"
#include "core/timing/buffer_stages.h"
#include "core/timing/stall_rules.h"
#include "core/timing/start_rules.h"
#include "core/timing/start_timeline.h"
#include "core/timing/track_starts.h"
#include "core/trace.h"
#include "cover_art.h"
#include "device_directory.h"
#include "device_volume.h"
#include "restart/bridge.h"
#include "restart/resume.h"
#include "session/session_keeper.h"
#include "settings.h"
#include "settings_scope.h"
#include "status.h"
#include "video/compose/seek_watch.h"
#include "video/picture_keeper.h"
#include "video/video_board.h"
#include "video/video_pipeline.h"
#include "video/video_settings.h"
#include "video/visualizers/visualizer_choices.h"

namespace foc {
namespace {

using namespace std::chrono_literals;

constexpr GUID kOutputGuid = {0x76f9d752, 0x6c4e, 0x4fdd, {0x99, 0x3b, 0x65, 0x61, 0x8d, 0xe2, 0x09, 0x4c}};

// How long instantiation waits for a remembered-but-not-yet-seen device.
constexpr auto kDeviceWait = 3s;
// How long the device gets to connect back for the audio after being told to load it.
// It normally does so within a second; silence this long means it cannot reach us.
constexpr auto kFetchTimeout = 10s;
constexpr double kMinBufferSeconds = 0.25;
constexpr double kMaxBufferSeconds = 10.0;
constexpr unsigned kLeastBitDepth = 16;
constexpr unsigned kDefaultBitDepth = 24;
constexpr unsigned kMaxBitDepth = 24;
constexpr unsigned kMaxChannels = 2;
// foobar2000 treats this and anything below as silence.
constexpr double kMuteDecibels = -100.0;
constexpr double kDecibelBase = 10.0;
constexpr double kDecibelsPerDecade = 20.0;

// foobar2000 uses 32-bit samples in its x86 build and 64-bit ones elsewhere;
// PcmStream accepts either.
static_assert(std::is_floating_point_v<audio_sample>);

// One HTTP server for the whole process, alive while any output instance exists.
std::shared_ptr<StreamServer> acquire_stream_server() {
  static Mutex mutex;
  static std::weak_ptr<StreamServer> shared FOC_GUARDED_BY(mutex);
  const MutexLock lock(mutex);
  if (std::shared_ptr<StreamServer> existing = shared.lock()) {
    return existing;
  }
  auto server = std::make_shared<StreamServer>(settings::http_port());
  if (!server->ok()) {
    throw pfc::exception(("Chromecast: cannot start the stream server: " + server->error()).c_str());
  }
  shared = server;
  return server;
}

std::uint64_t next_load_id() noexcept {
  static std::atomic<std::uint64_t> counter{0};
  return ++counter;
}

std::string format_with(const metadb_handle_ptr& track, const std::string& pattern) {
  if (pattern.empty()) {
    return {};
  }
  titleformat_object::ptr script;
  titleformat_compiler::get()->compile_safe(script, pattern.c_str());
  pfc::string8 text;
  track->format_title(nullptr, text, script, nullptr);
  // Title formatting yields "?" for a missing field; show nothing instead.
  return text == "?" ? std::string() : std::string(text.c_str());
}

// What has been learned about delivery to one device, kept for the life of the
// process so that a new stream starts with the buffer depth the link has needed.
class LinkProfile {
 public:
  [[nodiscard]] static std::shared_ptr<LinkProfile> for_device(const DeviceId& device) {
    static Mutex mutex;
    static std::map<DeviceId, std::shared_ptr<LinkProfile>> profiles FOC_GUARDED_BY(mutex);
    const MutexLock lock(mutex);
    std::shared_ptr<LinkProfile>& profile = profiles[device];
    if (!profile) {
      profile = std::make_shared<LinkProfile>();
    }
    return profile;
  }

  // Adds one observation and returns the longest delay in the rolling window
  // (the last 20 to 30 minutes).
  std::uint32_t record(std::uint32_t delay_ms) FOC_EXCLUDES(mutex_) {
    constexpr auto kRotation = 10min;
    const MutexLock lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    if (now - rotated_ >= kRotation) {
      delays_.rotate();
      rotated_ = now;
    }
    delays_.record(delay_ms);
    return delays_.worst_ms();
  }
  [[nodiscard]] std::uint32_t worst_ms() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return delays_.worst_ms();
  }
  [[nodiscard]] std::string describe() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return delays_.describe();
  }
  [[nodiscard]] DelayHistogram::Counts counts() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return delays_.counts();
  }

  // The bytes a start with a picture waits for on this device: `base`, or more after a start of
  // late that stalled (start_rules::StartStepUp).
  [[nodiscard]] std::uint64_t start_bytes(std::uint64_t base) const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return step_up_.wanted(base, std::chrono::steady_clock::now());
  }
  // A start that stopped to buffer right after it was told to play, on `had` bytes: what the
  // next start waits for.
  std::uint64_t start_stalled(std::uint64_t base, std::uint64_t had) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    return step_up_.stalled(base, had, std::chrono::steady_clock::now());
  }

 private:
  mutable Mutex mutex_;
  DelayHistogram delays_ FOC_GUARDED_BY(mutex_);
  start_rules::StartStepUp step_up_ FOC_GUARDED_BY(mutex_);
  std::chrono::steady_clock::time_point rotated_ FOC_GUARDED_BY(mutex_) = std::chrono::steady_clock::now();
};

// Asks made through cast_settings_changed (each output looks at the count on its own thread).
std::atomic<std::uint64_t> g_changes{0};

class OutputChromecast : public output_impl {
 public:
  // (The depth is ours to choose - 24 bits, or 16 by the setting - not foobar2000's
  // per-device one: see device_property().)
  OutputChromecast(const GUID& device, double buffer_length, bool /*dither*/, t_uint32 /*bit_depth*/)
      : buffer_seconds_(std::clamp(buffer_length, kMinBufferSeconds, kMaxBufferSeconds)),
        bits_per_sample_(settings::sixteen_bits() ? kLeastBitDepth : kDefaultBitDepth) {
    DeviceDirectory& directory = DeviceDirectory::instance();
    directory.refresh_manual_devices();
    const std::optional<DeviceInfo> info =
        directory.registry().find_online(device_id_from_guid(device), kDeviceWait);
    if (!info) {
      throw exception_output_device_not_found();
    }
    device_name_ = info->name;
    device_model_ = info->model;
    no_screen_ = !shows_pictures(*info);
    device_key_ = pfc::print_guid(device).c_str();
    server_ = acquire_stream_server();
    position_check_seconds_ = settings::position_check_seconds();
    const CastSession::Options options{.stop_app_on_close = settings::stop_app_on_close(),
                                       .take_over = resume::handing_over(),
                                       .app_id = settings::receiver_app_id(),
                                       .steady_status_poll_seconds = position_check_seconds_};
    session_key_ = {.host = info->host,
                    .app_id = options.app_id,
                    .poll_seconds = options.steady_status_poll_seconds,
                    .port = info->port,
                    .stop_app_on_close = options.stop_app_on_close};
    // The one kept from the output before this (a stop, and a start again), if it is
    // this device's and still ready: no connection to make, no receiver to launch.
    session_ = SessionKeeper::instance().take(session_key_);
    const bool kept = session_ != nullptr;
    if (!kept) {
      session_ = std::make_unique<CastSession>(CastEndpoint{.host = info->host, .port = info->port}, options);
    }
    wake_on_demand_ = fb2k::configStore::get()->getConfigInt("foo_out_chromecast.wake_on_demand", 1) != 0;
    // (Unlisted, to compare: buffering_with_picture 0 lets the sound past its picture while the device
    // buffers.)
    buffering_with_picture_ =
        fb2k::configStore::get()->getConfigInt("foo_out_chromecast.buffering_with_picture", 1) != 0;
    if (wake_on_demand_) {
      session_->wake_on_state(update_wake_);
    }
    bridge::set_wake(update_wake_);
    refresh_settings();
    log(LogLevel::Info, "{} \"{}\" at {}:{}", kept ? "session kept from before the stop:" : "connecting to",
        device_name_, info->host, info->port);

    // Let foobar2000's volume UI reach the device through this session. Nothing is
    // sent now: the device keeps whatever volume it has, and reports it to us.
    volume_ = DeviceVolume::for_device(device_id_from_guid(device));
    link_ = LinkProfile::for_device(device_id_from_guid(device));
    volume_->attach(DeviceVolume::Link{
        .set_level = [session = session_.get()](double level) { session->set_volume(level); },
        .set_muted = [session = session_.get()](bool muted) { session->set_muted(muted); }});
  }

  ~OutputChromecast() {
    // First, so no volume request can reach the session while it is being torn down.
    volume_->detach();
    bridge::forget_wake(update_wake_);
    log_link_summary();
    StatusBoard::instance().set_inactive();
    if (core_api::is_shutting_down() && settings::resume_on_restart() && !segments_.empty()) {
      // foobar2000 is closing mid-playback. Let the device play out what it holds,
      // so that a restart can pick up from there (see resume.cpp): no unload, no
      // stop, and the receiver application stays.
      session_->leave_running();
      end_streams_in_order();
      for (const Segment& segment : segments_) {
        segment.stream->abort();
        server_->withdraw(segment.path);
      }
      segments_.clear();
      return;
    }
    drop_streams();
    // The picture's pipeline outlives this output if its wait says so (picture_keeper.h):
    // foobar2000 ends an output at every stop, and the next start may want it again.
    PictureKeeper::instance().keep(
        std::move(picture_),
        {.visualiser = picture_visualiser_, .format = picture_format_, .on_demand = picture_on_demand_});
    // So does the device's session (session_keeper.h): the next start has no receiver
    // to launch. (Nothing below this needs it: the volume was detached first.)
    session_->wake_on_state(nullptr);  // this output's, not the next one's
    SessionKeeper::instance().keep(std::move(session_), std::move(session_key_));
  }

  OutputChromecast(const OutputChromecast&) = delete;
  OutputChromecast& operator=(const OutputChromecast&) = delete;
  OutputChromecast(OutputChromecast&&) = delete;
  OutputChromecast& operator=(OutputChromecast&&) = delete;

  // ---- output

  void pause(bool state) override {
    paused_ = state;
    session_->set_paused(state || start_hold_.has_value());
    for (const Segment& segment : segments_) {
      segment.stream->set_paused(state);
    }
  }

  void volume_set(double decibels) override {
    volume_decibels_ = decibels;
    apply_volume();
  }

  unsigned get_forced_sample_rate() override { return settings::forced_sample_rate(); }

  // Cast audio is stereo; have foobar2000 down-mix anything wider.
  unsigned get_forced_channel_mask() override { return audio_chunk::channel_config_stereo; }

  // The track the next samples belong to (foobar2000 2.25+).
  void hint_source(fb2k::objRef source) override {
    metadb_handle_ptr track;
    // `&=` is the SDK's service-query operator: it yields whether `source` is a track.
    // NOLINTNEXTLINE(bugprone-assignment-in-if-condition)
    if (!(track &= source)) {
      return;
    }
    // foobar2000 may name the same track more than once: a boundary is a different track,
    // or the same one again as a repeat (core/timing/track_starts.h). The cover is looked up
    // again only for a different track.
    const bool changed = track_ != track;
    const bool started =
        track_starts::starts(track_starts::Naming{.same_track = !changed,
                                                  .streaming = !segments_.empty(),
                                                  .frames_into_track = frames_total_ - track_from_frame_,
                                                  .length_seconds = track->get_length(),
                                                  .sample_rate = format_.sample_rate});
    if (started) {
      track_from_frame_ = frames_total_;
      if (!changed) {
        VideoBoard::instance().add_event("Track: the same track again (a repeat): its time starts at 0:00");
      }
    }
    // (With a picture the screen is the picture, and its layout shows the track itself:
    // nothing on the device's own screen needs a new stream, so the stream goes on.)
    if (per_track_ && !picture_sent_ && started && track_.is_valid() && !segments_.empty()) {
      boundary_pending_ = true;
    }
    track_ = track;
    if (picture_ && started) {
      picture_->set_track(track);
    }
    title_ = format_with(track, settings::title_format());
    artist_ = format_with(track, settings::artist_format());
    album_ = format_with(track, settings::album_format());
    track_seconds_ = std::max(0.0, track->get_length());
    if (!settings::show_cover_art()) {
      cover_art_.reset();
    } else if (!cover_art_ || changed) {
      cover_art_ = std::make_shared<CoverArtRequest>(track, server_);
    }
  }

  // Set by a delivery while a start is held (PcmStream::wake_on_delivery) and by any change of the device's
  // state (CastSession::wake_on_state: a stall, a start, a stop): foobar2000 calls update() at once
  // instead of at its own pace (~200 ms between calls measured, 2026-12-22). Those are the exceptions to
  // the coalesced waits. (Unlisted: wake_on_demand 0 leaves it unset, to compare.)
  pfc::eventHandle_t get_trigger_event() override {
    return update_wake_->valid() ? update_wake_->get() : pfc::eventInvalid;
  }

 protected:
  // ---- output_impl

  void on_update() override {
    (*update_wake_).reset();  // (the event's own reset, not the pointer's)
    const SessionSnapshot snapshot = session_->snapshot();
    volume_->report(snapshot.volume_level, snapshot.volume_muted);
    if (snapshot.phase == SessionPhase::Failed) {
      if (snapshot.failure == SessionFailure::Interrupted) {
        throw exception_output_interrupted();
      }
      throw pfc::exception(("Chromecast \"" + device_name_ + "\": " + snapshot.error).c_str());
    }
    release_start_hold(false, snapshot.started_again);
    watch_picture();
    follow_settings();
    const MediaSnapshot& media = snapshot.media;
    retire_played_segments(media.load_id);
    const Segment* current = find_segment(media.load_id);
    if (current == nullptr) {
      return;  // the device has not been told about any of our streams yet
    }
    if (media.player_state == PlayerState::Playing && current->stream->waiting_to_play()) {
      current->stream->restart_clock();  // a queued stream's turn has come
    }
    adapt_pacing(*current->stream, media);
    follow_bridge(*current, media);
    tell_untold_stalls(*current->stream, media);
    watch_start(*current, media);
    watch_stuck(*current, snapshot);
    check_stream_was_fetched(*current->stream, media);
    if (media.load_failed || media.idle_reason == IdleReason::Error) {
      if (current->stream->has_had_reader()) {
        // It had fetched the stream: the network between them changed or dropped, and
        // loading it again (cast_session) did not bring it back - nor a new stream from there.
        if (lost_stream_given_again(*current, media)) {
          return;
        }
        throw pfc::exception(("Chromecast \"" + device_name_ +
                              "\" lost the stream and could not get it back (did the network change?). "
                              "Play again to restart it.")
                                 .c_str());
      }
      if (media.load_unanswered) {
        // Over the connection it does answer on: not a firewall's doing.
        static_assert(cast::kMostLoadTries == 3, "the message says how many");
        throw pfc::exception(("Chromecast \"" + device_name_ +
                              "\" did not answer when told to play (asked three times). Play again to retry.")
                                 .c_str());
      }
      throw pfc::exception(("Chromecast \"" + device_name_ +
                            "\" could not play the stream. Check that Windows Firewall lets the device reach "
                            "foobar2000 on TCP port " +
                            std::to_string(server_->port()) + ".")
                               .c_str());
    }
    if (media.idle_reason == IdleReason::Cancelled || media.idle_reason == IdleReason::Interrupted) {
      // Somebody stopped playback on the device itself.
      throw exception_output_interrupted();
    }
  }

  void open(const audio_chunk::spec_t& spec) override {
    if (spec.chanCount == 0 || spec.chanCount > kMaxChannels) {
      throw exception_output_unsupported_stream_format();
    }
    drop_streams();
    format_ = PcmFormat{.sample_rate = spec.sampleRate,
                        .channels = static_cast<std::uint16_t>(spec.chanCount),
                        .bits_per_sample = static_cast<std::uint16_t>(bits_per_sample_)};
  }

  t_size can_write_samples() override {
    // At a track boundary the next write opens a fresh, empty stream.
    if (segments_.empty() && resume::seek_due()) {
      return 0;  // after a restart: no stream before the position is where the device's old one ends
    }
    if (segments_.empty() || boundary_pending_) {
      return capacity_frames();
    }
    return segments_.back().stream->writable_frames();
  }

  void write(const audio_chunk& chunk) override {
    if (segments_.empty()) {
      // A fresh stream: its track's place starts from where a seek went (else where the
      // track began) - so a repeat after it is still told apart (hint_source).
      constexpr std::chrono::milliseconds kSeekJustNow{3000};
      if (const std::optional<double> at = recent_seek(track_, kSeekJustNow); at) {
        const auto into = static_cast<std::uint64_t>(std::max(0.0, *at) * format_.sample_rate);
        track_from_frame_ = frames_total_ - std::min(frames_total_, into);
      }
      trace::first_audio();
      refresh_settings();
      start_segment(resume::take_first_stream() ? RequestKind::TakeOver : RequestKind::Load);
    } else if (std::exchange(boundary_pending_, false)) {
      // A new track begins with these samples: close the previous track's stream and
      // queue a new one. The device finishes the old one, then moves on by itself,
      // taking the new title, artwork and duration with it.
      segments_.back().stream->finish();
      start_segment(RequestKind::Enqueue);
    }
    const std::span<const audio_sample> samples(chunk.get_data(), chunk.get_used_size());
    segments_.back().stream->write(samples, gain_);
    frames_total_ += chunk.get_sample_count();
    // (The start's notes: how the sound came from foobar2000, every half second of it.)
    if (start_timeline::noting()) {
      const std::uint64_t written = segments_.back().stream->frames_written();
      if (const std::uint64_t half = (written * 2) / std::max<std::uint32_t>(format_.sample_rate, 1);
          half != noted_half_seconds_) {
        noted_half_seconds_ = half;
        constexpr double kHalves = 2.0;
        start_timeline::note(
            std::format("sound handed over to {:.1f} s", static_cast<double>(half) / kHalves));
      }
    }
    if (picture_) {
      picture_->sound(samples);
    }
  }

  t_size get_latency_samples() override { return get_latency_samples_v2().soft; }

  // Latency = what foobar2000 has handed over minus what the device has played,
  // summed over every stream the device has not finished yet.
  latencySamples_t get_latency_samples_v2() override {
    if (segments_.empty()) {
      return {.soft = 0, .hard = 0};
    }
    const MediaSnapshot media = session_->media();
    const Segment* current = find_segment(media.load_id);
    std::uint64_t queued = 0;
    bool reached_current = current == nullptr;  // none playing yet: everything is queued
    for (const Segment& segment : segments_) {
      if (&segment == current) {
        reached_current = true;
        const std::uint64_t unplayed = unplayed_frames(segment, media);
        queued += unplayed;
        if (const std::shared_ptr<video::VideoFrames>& video = segment.stream->video(); video != nullptr) {
          video->note_played(segment.stream->frames_written() - unplayed);  // (its picture's deadline)
        }
      } else if (reached_current) {
        queued += segment.stream->frames_written();  // waiting behind the playing stream
      }
      // Streams before the playing one have been played out completely.
    }
    trace_levels(current, media);
    const auto total = static_cast<std::size_t>(queued);
    const bool progressing = current != nullptr && media.player_state == PlayerState::Playing;
    return {.soft = total, .hard = progressing ? total : 0};
  }

  void on_flush() override {
    trace::flush();
    if (segments_.empty()) {
      resume::seek_landed();
    }
    drop_streams();
    skipped_ = true;  // what comes next replaces what was playing: a skip or a seek
  }

  void on_force_play() override {
    if (!segments_.empty()) {
      // End of the stream: the device plays out its buffer, then reports FINISHED.
      segments_.back().stream->finish();
      release_start_hold(true, std::nullopt);  // nothing more is coming to wait for
    }
  }

 private:
  // One HTTP stream handed (or about to be handed) to the device. In continuous
  // mode there is only ever one; in per-track mode the device may still be playing
  // one while the next is already being filled.
  struct Segment {
    std::shared_ptr<PcmStream> stream;
    std::string path;
    std::uint64_t load_id = 0;
    // Kept alive (and so published) for as long as the device may still fetch it.
    std::shared_ptr<CoverArtRequest> cover_art;
  };

  enum class RequestKind : std::uint8_t {
    Load,     // replace whatever the device is playing
    Enqueue,  // play after the stream before it
    // The first stream after a restart of foobar2000: after what the device still plays from
    // before it, if it does (LoadRequest::after_playing).
    TakeOver
  };

  // Re-reads the settings that shape a stream. foobar2000 keeps one output object
  // alive across stop and play, so reading them only in the constructor would make a
  // change wait until the object happens to be recreated. Called whenever a fresh
  // stream starts: at play, after a seek, after a manual track change.
  void refresh_settings() {
    const bool per_track = settings::stream_per_track();
    const bool device_volume = settings::control_device_volume();
    const bool debug = settings::debug_logging();
    set_log_level(debug ? LogLevel::Debug : LogLevel::Info);
    apply_volume();  // the fixed attenuation may have changed
    if (settings_logged_ && per_track == per_track_ && device_volume == device_volume_) {
      return;
    }
    // foobar2000 asks an output for its volume control only when the output device
    // is (re)announced; say so when the volume mode changes, or the change would
    // wait until the user re-selects the device.
    if (settings_logged_ && device_volume != device_volume_) {
      DeviceDirectory::instance().announce_devices();
    }
    per_track_ = per_track;
    device_volume_ = device_volume;
    settings_logged_ = true;
    apply_volume();
    log(LogLevel::Info,
        "settings: {}, device buffer {} ms, send interval {} ms, {} volume, "
        "attenuation {} dB, protocol log {}",
        per_track_ ? "one stream per track" : "continuous gapless stream", settings::lead_ms(),
        settings::send_interval_ms(), device_volume_ ? "device" : "digital",
        settings::stream_attenuation_db(), debug ? "on" : "off");
    if (send_interval_ms() < settings::send_interval_ms()) {
      log(LogLevel::Info,
          "send interval limited to {} ms (at most a quarter of the device buffer and half of "
          "foobar2000's "
          "buffer length)",
          send_interval_ms());
    }
  }

  // Works out the gain applied to the samples in write(): the fixed attenuation
  // from the settings, plus foobar2000's volume when that is handled digitally.
  void apply_volume() {
    const double trim =
        std::pow(kDecibelBase, -static_cast<double>(settings::stream_attenuation_db()) / kDecibelsPerDecade);
    if (device_volume_) {
      // The device owns its volume: foobar2000 adjusts it through DeviceVolume, in
      // steps, and its dB value means nothing here.
      gain_ = trim;
    } else if (volume_decibels_ <= kMuteDecibels) {
      gain_ = 0.0;
    } else {
      // 0 dB is exactly 1.0, i.e. no change.
      gain_ = trim * std::pow(kDecibelBase, std::min(volume_decibels_, 0.0) / kDecibelsPerDecade);
    }
  }

  [[nodiscard]] std::size_t capacity_frames() const {
    return static_cast<std::size_t>(buffer_seconds_ * format_.sample_rate);
  }

  [[nodiscard]] const Segment* find_segment(std::uint64_t load_id) const {
    const auto found = std::ranges::find_if(
        segments_, [load_id](const Segment& segment) { return segment.load_id == load_id; });
    return found != segments_.end() ? &*found : nullptr;
  }

  // Frames of the stream the device is on that it has not played yet.
  // For the trace, about once a second while playing: how much audio is waiting in
  // our buffer and how much the device holds. Answers "how close to running dry?"
  // with a measurement. Between the seconds the stream's stages are looked at too
  // (kStageLook): the second's lowest and highest on the device, for the Chromecast
  // page. A second the device spends stopped to buffer goes to the page alone.
  void trace_levels(const Segment* current, const MediaSnapshot& media) {
    constexpr auto kLevelTraceInterval = 1s;
    constexpr auto kStageLook = 100ms;
    const auto now = std::chrono::steady_clock::now();
    const bool stopped = stall_started_.has_value() && media.player_state == PlayerState::Buffering;
    if (current == nullptr || (media.player_state != PlayerState::Playing && !stopped)) {
      return;
    }
    if (now - stage_looked_ >= kStageLook) {
      stage_looked_ = now;
      const buffer_stages::Stages stages = stages_now(*current, media);
      stage_low_ = std::min(stage_low_, stages.on_device);
      stage_high_ = std::max(stage_high_, stages.on_device);
    }
    if (now - last_level_trace_ < kLevelTraceInterval) {
      return;
    }
    last_level_trace_ = now;
    const std::uint64_t written = current->stream->frames_written();
    const std::uint64_t read = current->stream->frames_read();
    const std::uint64_t played = written - unplayed_frames(*current, media);
    const std::uint32_t queued_ms = to_ms(written - std::min(written, read));
    const std::uint32_t device_ms = to_ms(read - std::min(read, played));
    const buffer_stages::Stages stages = stages_now(*current, media);
    const Levels levels{.queued_ms = queued_ms,
                        .device_ms = device_ms,
                        .on_device_ms = to_ms(stages.on_device),
                        .in_flight_ms = to_ms(stages.in_flight),
                        .waiting_ms = to_ms(stages.waiting),
                        .on_device_low_ms = to_ms(std::min(stage_low_, stages.on_device)),
                        .on_device_high_ms = to_ms(std::max(stage_high_, stages.on_device)),
                        .stopped = stopped || stopped_unseen_};
    stage_low_ = UINT64_MAX;
    stage_high_ = 0;
    stopped_unseen_ = false;
    if (stopped) {
      publish_status("stopped to buffer", levels, std::nullopt);
      return;
    }
    constexpr unsigned kConfigEvery = 10;
    if (level_traces_++ % kConfigEvery == 0) {
      trace::stream_config(in_use_);
    }
    trace::buffer_level(queued_ms, device_ms);
    const std::optional<std::uint32_t> delay = adapt_lead(*current);
    round_trips_ = current->stream->take_round_trips().value_or(PcmStream::RoundTrips{});
    renew_before_the_limit(*current->stream);
    publish_status("playing", levels, delay);
    note_second(delay, queued_ms, device_ms);
  }

  // The stream's stages now (core/timing/buffer_stages.h), in frames of its sound.
  [[nodiscard]] buffer_stages::Stages stages_now(const Segment& current, const MediaSnapshot& media) const {
    const PcmStream& stream = *current.stream;
    const std::uint64_t written = stream.frames_written();
    const std::uint64_t played = written - unplayed_frames(current, media);
    return buffer_stages::stages_of({.played = played,
                                     .delivered = stream.frames_delivered(),
                                     .sent = stream.frames_sent(),
                                     .written = written});
  }

  [[nodiscard]] std::uint32_t to_ms(std::uint64_t frames) const {
    constexpr std::uint64_t kMillisecondsPerSecond = 1000;
    return static_cast<std::uint32_t>((frames * kMillisecondsPerSecond) / format_.sample_rate);
  }

  // On teardown: what delivery to this device looked like. Must not throw.
  void log_link_summary() const noexcept {
    try {
      if (const std::string delays = link_->describe(); !delays.empty()) {
        log(LogLevel::Info, "\"{}\" delivery delays, seconds observed in each range: {}", device_name_,
            delays);
      }
    } catch (...) {  // NOLINT(bugprone-empty-catch): a summary line is not worth failing teardown for
    }
  }

  // The lead that covers a delivery outage of `worst_ms` twice over, plus a second;
  // never below the configured lead. Digital volume is applied to the samples, so
  // there a deep lead would delay the volume slider: it is kept short.
  [[nodiscard]] std::uint32_t lead_for(std::uint32_t worst_ms) const {
    constexpr std::uint32_t kOutageFactor = 2;
    constexpr std::uint32_t kMarginMs = 1000;
    constexpr std::uint32_t kMaxLeadMs = 60000;
    constexpr std::uint32_t kMaxDigitalVolumeLeadMs = 5000;
    const std::uint32_t base = base_lead();
    if (base == 0) {
      return 0;
    }
    if (!settings::adaptive_lead()) {
      return base;
    }
    const std::uint32_t ceiling = std::max(base, device_volume_ ? kMaxLeadMs : kMaxDigitalVolumeLeadMs);
    return std::clamp((std::min(worst_ms, kMaxLeadMs) * kOutageFactor) + kMarginMs, base, ceiling);
  }

  // The device buffer as set; where the volume slider acts on the samples, everything already sent
  // is heard at the old volume: kept short, whatever the setting says.
  [[nodiscard]] std::uint32_t base_lead() const {
    constexpr std::uint32_t kDigitalVolumeLeadMs = 3000;
    const std::uint32_t base = settings::lead_ms();
    return device_volume_ ? base : std::min(base, kDigitalVolumeLeadMs);
  }

  // The lead a stream runs with on its way to `target` (core/timing/start_rules.h): a
  // stream that begins playback anew begins shallow and deepens while playback stays
  // steady.
  [[nodiscard]] std::uint32_t ramped_lead(std::uint32_t target) const {
    if (!ramping_) {
      return target;
    }
    std::optional<std::chrono::milliseconds> steady;
    if (steady_since_) {
      steady = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                     *steady_since_);
    }
    return start_rules::ramped_lead_ms(target, steady);
  }

  // What the stream is to run with now: the target, or on the way to it (ramped_lead); while
  // a bridge over a restart is wanted (restart/bridge.h), no less than the bridge - whatever
  // the ramp and the digital volume's short buffer say: foobar2000 is about to go.
  [[nodiscard]] std::uint32_t lead_to_run() const {
    const std::uint32_t target = ramped_lead(lead_target_ms_);
    return target == 0 ? 0 : std::max(target, bridge_ms_);
  }

  // A bridge over a restart began or ended: the stream's lead follows at once, and while it
  // fills the device's holding is told (what was read and not played).
  void follow_bridge(const Segment& current, const MediaSnapshot& media) {
    constexpr std::uint64_t kMillisecondsPerSecond = 1000;
    const std::uint32_t wanted = bridge::wanted_ms();
    if (wanted != bridge_ms_) {
      constexpr double kMillisecondsPerSecondReal = 1000.0;
      bridge_ms_ = wanted;
      current.stream->set_bridging(wanted != 0);
      if (const std::uint32_t target = lead_to_run(); target != 0 && target != lead_ms_) {
        bridge_picture(wanted != 0 && target > lead_ms_ ? target - lead_ms_ : 0);
        log(LogLevel::Info, "\"{}\": device buffer {:.2f} s -> {:.2f} s {}", device_name_,
            lead_ms_ / kMillisecondsPerSecondReal, target / kMillisecondsPerSecondReal,
            wanted != 0 ? "for the restart" : "(foobar2000 did not restart)");
        lead_ms_ = target;
        in_use_.lead_ms = target;
        current.stream->set_lead_frames(
            static_cast<std::size_t>((std::uint64_t{target} * format_.sample_rate) / kMillisecondsPerSecond));
      }
    }
    if (wanted != 0) {
      bridge::progress(held_ms(current, media));
    }
  }

  // The picture goes as far ahead as the sound, in the time the sound takes: foobar2000 hands
  // sound over at about four times its playing speed (measured: 7 s more in 1.3-1.9 s).
  void bridge_picture(std::uint32_t more_ms) {
    constexpr std::uint32_t kSoundSpeed = 4;
    constexpr std::uint32_t kLeastMs = 1000;
    if (picture_ != nullptr) {
      picture_->bridge(more_ms, more_ms == 0 ? 0 : std::max(more_ms / kSoundSpeed, kLeastMs));
    }
  }

  // What the device has been sent of `segment` and not played, ms.
  [[nodiscard]] std::uint32_t held_ms(const Segment& segment, const MediaSnapshot& media) const {
    // (With a picture: what its fragments carried, not what the muxer still held for pictures to come.)
    const std::uint64_t sent = segment.stream->frames_sent();
    const std::uint64_t played = segment.stream->frames_written() - unplayed_frames(segment, media);
    return to_ms(sent - std::min(sent, played));
  }

  // foobar2000 is closing in the middle of a cast: the playing stream sends what it has and
  // ends at a whole fragment, so the device plays all of it out; the note for the next start
  // is told what the device then holds. Waits for the connection, briefly. Must not throw.
  void end_streams_in_order() noexcept {
    constexpr auto kMostWait = 700ms;
    constexpr auto kLook = 5ms;
    try {
      const MediaSnapshot media = session_->snapshot().media;
      const Segment* current = find_segment(media.load_id);
      if (current == nullptr || !current->stream->has_had_reader()) {
        return;
      }
      const auto began = std::chrono::steady_clock::now();
      current->stream->finish_at_once();
      while (!current->stream->ended() && std::chrono::steady_clock::now() - began < kMostWait) {
        std::this_thread::sleep_for(kLook);
      }
      const auto took =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began);
      if (current->stream->ended()) {
        log(LogLevel::Info, "\"{}\": stream ended cleanly as foobar2000 closed, in {} ms", device_name_,
            took.count());
      } else {
        log(LogLevel::Info, "\"{}\": stream cut off as foobar2000 closed: its end was not sent within {} ms",
            device_name_, took.count());
      }
      resume::held_at_close(held_ms(*current, session_->snapshot().media));
    } catch (...) {  // NOLINT(bugprone-empty-catch): closing goes on without the orderly end
    }
  }

  // Once a second while playing: feed the link's record with the longest delivery
  // delay just measured, and deepen the device's buffer if the record now calls for
  // it. Raising is immediate and needs no new stream; lowering waits until the
  // long delays have aged out of the record, and then moves in clear steps.
  // Returns the delay it recorded.
  std::optional<std::uint32_t> adapt_lead(const Segment& current) {
    constexpr std::uint32_t kLowerStepMs = 1000;
    constexpr std::uint64_t kMillisecondsPerSecond = 1000;
    constexpr double kMillisecondsPerSecondReal = 1000.0;
    const std::optional<std::uint32_t> delay = current.stream->take_worst_delivery_delay();
    // A second in which nothing was measured adds nothing to the record.
    const std::uint32_t worst = delay ? link_->record(*delay) : link_->worst_ms();
    const std::uint32_t wanted = lead_for(worst);
    if (wanted != 0 && (wanted > lead_target_ms_ || wanted + kLowerStepMs <= lead_target_ms_)) {
      StatusBoard::instance().add_event(
          std::format("device buffer {:.1f} s -> {:.1f} s (longest delay {:.1f} s)",
                      lead_target_ms_ / kMillisecondsPerSecondReal, wanted / kMillisecondsPerSecondReal,
                      worst / kMillisecondsPerSecondReal));
      log(LogLevel::Info, "\"{}\": device buffer {} -> {} ms (longest delivery delay recently: {} ms)",
          device_name_, lead_target_ms_, wanted, worst);
      lead_target_ms_ = wanted;
      if (picture_ != nullptr) {
        picture_->set_lead(lead_target_ms_);
      }
    }
    // What the stream runs with: the target, or on the way to it (ramped_lead).
    if (!steady_since_) {
      steady_since_ = std::chrono::steady_clock::now();
    }
    const std::uint32_t target = lead_to_run();
    if (target == 0 || target == lead_ms_) {
      return delay;
    }
    if (bridge_ms_ == 0 && ramping_ && target == lead_target_ms_) {
      ramping_ = false;
      VideoBoard::instance().add_event(std::format(
          "Buffer on the device: grown to {:.0f} s (playback steady)", target / kMillisecondsPerSecondReal));
    }
    lead_ms_ = target;
    in_use_.lead_ms = target;
    current.stream->set_lead_frames(
        static_cast<std::size_t>((std::uint64_t{target} * format_.sample_rate) / kMillisecondsPerSecond));
    return delay;
  }

  // The once-a-second report for the preferences page.
  // A second's buffer figures (trace_levels).
  struct Levels {
    std::uint32_t queued_ms = 0;
    std::uint32_t device_ms = 0;
    std::uint32_t on_device_ms = 0;
    std::uint32_t in_flight_ms = 0;
    std::uint32_t waiting_ms = 0;
    std::uint32_t on_device_low_ms = 0;
    std::uint32_t on_device_high_ms = 0;
    bool stopped = false;
  };

  void publish_status(std::string_view state, const Levels& levels,
                      std::optional<std::uint32_t> delay_ms) const {
    StatusSnapshot report;
    report.device = device_name_;
    report.state = std::string(state);
    report.sample_rate = in_use_.sample_rate;
    report.bits_per_sample = in_use_.bits_per_sample;
    report.buffer_ms = in_use_.buffer_ms;
    report.lead_configured_ms = settings::lead_ms();
    report.lead_base_ms = base_lead();
    report.lead_target_ms = lead_target_ms_;
    report.lead_ms = lead_ms_;
    report.send_interval_ms = in_use_.send_interval_ms;
    report.flac = flac_in_use_;
    report.queued_ms = levels.queued_ms;
    report.device_ms = levels.device_ms;
    report.on_device_ms = levels.on_device_ms;
    report.in_flight_ms = levels.in_flight_ms;
    report.waiting_ms = levels.waiting_ms;
    report.on_device_low_ms = levels.on_device_low_ms;
    report.on_device_high_ms = levels.on_device_high_ms;
    report.stopped = levels.stopped;
    report.delay_observed = delay_ms.has_value();
    report.last_delay_ms = delay_ms.value_or(0);
    report.round_trip_us = delay_ms.has_value() ? round_trips_.mean_us : 0;
    report.round_trip_spread_us = round_trips_.spread_us;
    report.worst_delay_ms = link_->worst_ms();
    report.delays = link_->counts();
    report.sound = sound_now();
    StatusBoard::instance().publish(report);
  }

  // The sound's seconds as the encoder closed them (FlacEncoder::Tally::seconds): the newest one's
  // rate and bits, and the last ones for the Codec page's strips - a second of sound a column,
  // however the device reads the stream. Kept across streams (a stream a track).
  [[nodiscard]] SoundNow sound_now() const {
    if (segments_.empty() || !flac_in_use_) {
      return SoundNow{};
    }
    const PcmStream* const stream = segments_.back().stream.get();
    const FlacEncoder::Tally tally = stream->sound_tally();
    if (stream != tally_stream_) {
      tally_stream_ = stream;
      seconds_taken_ = 0;
    }
    SoundNow& now = sound_now_;
    constexpr std::uint64_t kHeld = FlacEncoder::Tally::kSeconds;
    const std::uint64_t oldest = tally.seconds_closed > kHeld ? tally.seconds_closed - kHeld : 0;
    for (std::uint64_t second = std::max(seconds_taken_, oldest); second < tally.seconds_closed; ++second) {
      const FlacEncoder::Tally::Second& closed = tally.seconds.at(second % kHeld);
      std::ranges::copy(std::span(now.seconds).subspan(1), now.seconds.begin());  // (one second along)
      now.seconds.back() = {.kbps = closed.kbps,
                            .kept_tenths = closed.kept_tenths,
                            .source_tenths = closed.source_tenths,
                            .headroom_tenths = closed.headroom_tenths,
                            .top_hundreds = closed.top_hundreds,
                            .noise_under = closed.noise_under,
                            .level = closed.level};
      now.seconds_known = std::min<std::uint32_t>(now.seconds_known + 1, SoundNow::kSeconds);
      now.known = true;
      now.kbps = closed.kbps;
      now.kept_tenths = closed.kept_tenths;
      now.source_tenths = closed.source_tenths;
      now.headroom_tenths = closed.headroom_tenths;
      now.noise_under = closed.noise_under;
    }
    seconds_taken_ = tally.seconds_closed;
    constexpr std::uint64_t kBitsPerKilobit = 1000;
    now.bits = format_.bits_per_sample;
    now.pcm_kbps = static_cast<std::uint32_t>(
        ((std::uint64_t{format_.sample_rate} * format_.channels * format_.bits_per_sample) +
         (kBitsPerKilobit / 2)) /
        kBitsPerKilobit);
    now.block = tally.block;
    now.level = tally.level;
    now.top_hz = tally.top_hz;
    now.ceiling_hz = tally.ceiling_hz;
    now.lowered_seconds =
        static_cast<std::uint32_t>(tally.lowered_frames / std::max<std::uint32_t>(format_.sample_rate, 1));
    now.follows = stream->shed().tuning.follows;
    now.variable_blocks = stream->shed().variable_blocks;
    now.note = shed_note_;
    return now;
  }

  [[nodiscard]] std::uint64_t unplayed_frames(const Segment& segment, const MediaSnapshot& media) const {
    const std::uint64_t written = segment.stream->frames_written();
    if (!media.acknowledged) {
      return written;
    }
    if (media.player_state == PlayerState::Idle && media.idle_reason == IdleReason::Finished) {
      return 0;
    }
    const double seconds = device_seconds(segment, media, std::chrono::steady_clock::now());
    // The device cannot have played more than it has been sent.
    const std::uint64_t played =
        std::min(static_cast<std::uint64_t>(seconds * format_.sample_rate), segment.stream->frames_read());
    return written - std::min(written, played);
  }

  // Where the device is in `segment`'s stream, in seconds: its last report carried on, but
  // never past what it has been sent - run past that, at its last report (stall_rules.h).
  [[nodiscard]] double device_seconds(const Segment& segment, const MediaSnapshot& media,
                                      std::chrono::steady_clock::time_point now) const {
    const double sent =
        static_cast<double>(segment.stream->frames_read()) / static_cast<double>(format_.sample_rate);
    return std::max(0.0, stall_rules::placed(media.position_seconds, media.position_at(now), sent));
  }

  // Pace the stream only while the device is actually playing it (or deliberately
  // paused). Whenever the device is trying to play but is not - starting up, or
  // re-buffering after a stumble - it gets everything that is ready: measured on a
  // real device, a stumble under real-time pacing lasted 10 s, without it 0 s. (With a
  // picture, ready is the sound as far as its picture: PcmStream's picture_bounds_buffering.)
  void adapt_pacing(PcmStream& stream, const MediaSnapshot& media) {
    const bool settled =
        paused_ || media.player_state == PlayerState::Playing || media.player_state == PlayerState::Paused;
    if (stream.set_pacing(settled)) {
      trace::pacing(settled);
      // And through a stall (not a start) the pacing clock stands still (PcmStream::set_stalled).
      stream.set_stalled(report_stall(stream, media, settled));
    }
  }

  // Says in the console when the device stops mid-stream to buffer, with how much
  // audio it had by our count, and when it resumes. A dropout should explain itself.
  // True if this is such a stop (not a start, not the device going on).
  [[nodiscard]] bool report_stall(const PcmStream& stream, const MediaSnapshot& media, bool settled) {
    constexpr std::uint64_t kMillisecondsPerSecond = 1000;
    const auto now = std::chrono::steady_clock::now();
    if (settled) {
      if (stall_started_) {
        const auto stalled =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - *stall_started_).count();
        log(LogLevel::Info, "\"{}\" is playing again after {} ms", device_name_, stalled);
        StatusBoard::instance().add_event(std::format("playing again after {} ms", stalled));
        VideoBoard::instance().add_event(std::format("Playing again after {} ms", stalled));
        // An audible gap counts as a delivery delay of that length, whatever caused it.
        (void)link_->record(static_cast<std::uint32_t>(stalled));
        stall_started_.reset();
      }
      return false;
    }
    if (media.player_state != PlayerState::Buffering || !stream.has_had_reader() ||
        media.position_seconds <= 1.0) {
      return false;  // starting up, not a stall
    }
    stall_started_ = now;
    if (const std::shared_ptr<video::VideoFrames>& video = stream.video(); video != nullptr) {
      video->note_stall();  // (the picture weighs the link with it: link_steps.h)
    }
    // How long the device's word took to reach this: from the status's arrival (the session's thread)
    // to here - foobar2000's next update, at once when woken (update_wake_).
    const auto seen_after =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - media.position_time).count();
    const std::uint64_t written = stream.frames_written();
    const std::uint64_t read = stream.frames_read();
    const auto played = std::min(
        static_cast<std::uint64_t>(std::max(0.0, media.position_seconds) * format_.sample_rate), read);
    log(LogLevel::Info,
        "\"{}\" stopped to buffer at {:.1f} s: by our count it held {} ms of audio, with {} ms more waiting "
        "here (seen {} ms after it said so)",
        device_name_, media.position_seconds,
        ((read - played) * kMillisecondsPerSecond) / format_.sample_rate,
        ((written - std::min(written, read)) * kMillisecondsPerSecond) / format_.sample_rate, seen_after);
    StatusBoard::instance().add_event(
        std::format("device stopped to buffer at {:.1f} s", media.position_seconds));
    VideoBoard::instance().add_event(
        std::format("Device stopped to buffer at {:.1f} s: seen {} ms after it said so",
                    media.position_seconds, seen_after));
    return true;
  }

  // The stalls report_stall did not see: a short one comes and goes between two of these looks
  // (the session counts them as the device's word arrives: stall_rules::noted). Each is told once
  // it is over, with how long it lasted, and counts as a delivery delay as report_stall's do.
  void tell_untold_stalls(const PcmStream& stream, const MediaSnapshot& media) {
    if (media.load_id != stalls_load_) {
      stalls_load_ = media.load_id;
      stalls_told_ = 0;
    }
    if (stall_started_) {
      stalls_told_ = media.stalls.count;  // report_stall tells this one
      return;
    }
    const std::optional<stall_rules::Untold> untold = stall_rules::untold(media.stalls, stalls_told_);
    if (!untold) {
      return;  // none, or one that lasts still (told once it is over)
    }
    stalls_told_ = media.stalls.count;
    stopped_unseen_ = true;  // (the Chromecast page's stops: trace_levels)
    const std::string more = untold->missed > 1
                                 ? std::format(" ({} more before it, as short)", untold->missed - 1)
                                 : std::string{};
    log(LogLevel::Info, "\"{}\" stopped to buffer at {:.1f} s for {} ms{}", device_name_, untold->position,
        untold->lasted.count(), more);
    StatusBoard::instance().add_event(std::format("device stopped to buffer at {:.1f} s for {} ms",
                                                  untold->position, untold->lasted.count()));
    VideoBoard::instance().add_event(std::format("Device stopped to buffer at {:.1f} s for {} ms{}",
                                                 untold->position, untold->lasted.count(), more));
    (void)link_->record(static_cast<std::uint32_t>(untold->lasted.count()));
    if (const std::shared_ptr<video::VideoFrames>& video = stream.video(); video != nullptr) {
      video->note_stall();
    }
  }

  // A start told to play on what its rules ask (release_start_hold), with a picture: if the device
  // says it plays and then stops to buffer within start_rules::kStartStallWithin, it wanted more
  // first, and the next starts on it wait for more (LinkProfile::start_stalled). Said in the Console
  // and on the pages, whatever its place (report_stall tells only those past its first second).
  void watch_start(const Segment& current, const MediaSnapshot& media) {
    if (!start_watch_) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - start_watch_->told > start_rules::kStartStallWithin || paused_) {
      start_watch_.reset();
      return;
    }
    if (current.load_id != start_watch_->load_id) {
      return;  // the device's word is still of the stream before
    }
    if (media.player_state == PlayerState::Playing) {
      start_watch_->playing = true;
      return;
    }
    if (media.player_state != PlayerState::Buffering || !start_watch_->playing) {
      return;
    }
    const StartWatch watched = *start_watch_;
    start_watch_.reset();
    constexpr double kMegabyte = 1e6;
    if (!step_up_on_) {
      const double told_s = std::chrono::duration<double>(now - watched.told).count();
      log(LogLevel::Info,
          "\"{}\" stopped to buffer {:.1f} s after it was told to play, holding {:.2f} MB of the stream "
          "(start_step_up 0: the next starts wait as set)",
          device_name_, told_s, static_cast<double>(watched.had) / kMegabyte);
      VideoBoard::instance().add_event(
          std::format("Stopped to buffer {:.1f} s after the start, holding {:.2f} MB", told_s,
                      static_cast<double>(watched.had) / kMegabyte));
      return;
    }
    const std::uint64_t before = start_bytes_;
    const std::uint64_t next = link_->start_stalled(set_start_bytes_, watched.had);
    const double after_s = std::chrono::duration<double>(now - watched.told).count();
    const double had_mb = static_cast<double>(watched.had) / kMegabyte;
    const double next_mb = static_cast<double>(next) / kMegabyte;
    log(LogLevel::Info,
        "\"{}\" stopped to buffer {:.1f} s after it was told to play, holding {:.2f} MB of the stream: "
        "its next starts with a picture wait for {:.2f} MB, not {:.2f} MB (for {} minutes, at most {:.0f} "
        "MB)",
        device_name_, after_s, had_mb, next_mb, static_cast<double>(before) / kMegabyte,
        start_rules::kStepUpKept.count(), static_cast<double>(start_rules::kMostStepUpBytes) / kMegabyte);
    // At the most it steps to, it may have held more than that and still stopped.
    const std::string_view most = next >= start_rules::kMostStepUpBytes ? " (the most)" : "";
    StatusBoard::instance().add_event(std::format(
        "device stopped to buffer right after the start: next starts wait for {:.1f} MB{}", next_mb, most));
    VideoBoard::instance().add_event(std::format(
        "Stopped to buffer {:.1f} s after the start, holding {:.2f} MB: the next starts wait for {:.2f} MB{}",
        after_s, had_mb, next_mb, most));
  }

  // A device that goes on buffering after it has been sent enough to go on is stuck: a
  // Chromecast stops trying after a minute of buffering (stall_rules.h). Its stream is loaded again
  // from where it stands - foobar2000 seeks to where it is playing, which is the device's
  // place (get_latency_samples_v2) - and the console says why.
  void watch_stuck(const Segment& current, const SessionSnapshot& snapshot) {
    constexpr std::uint64_t kMillisecondsPerSecond = 1000;
    const PcmStream& stream = *current.stream;
    const MediaSnapshot& media = snapshot.media;
    if (format_.sample_rate == 0) {
      return;
    }
    const bool buffering = snapshot.phase == SessionPhase::Ready && !paused_ && stream.has_had_reader() &&
                           media.player_state == PlayerState::Buffering && media.position_seconds > 1.0;
    const std::uint64_t read = stream.frames_read();
    if (!stuck_watch_.look(std::chrono::steady_clock::now(), buffering, current.load_id,
                           (read * kMillisecondsPerSecond) / format_.sample_rate)) {
      return;
    }
    const double held_s = std::max(
        0.0, (static_cast<double>(read) / static_cast<double>(format_.sample_rate)) - media.position_seconds);
    log(LogLevel::Info,
        "\"{}\" has gone on buffering at {:.1f} s for {} s while holding {:.1f} s of sound by our count: "
        "it is not going on by itself (a Chromecast stops trying after a minute of buffering). Its stream "
        "is loaded again from there.",
        device_name_, media.position_seconds, stall_rules::kStuckAfter.count(), held_s);
    const std::string event =
        std::format("Stuck buffering at {:.1f} s ({:.1f} s sent past it): loaded again from there",
                    media.position_seconds, held_s);
    StatusBoard::instance().add_event(event);
    VideoBoard::instance().add_event(event);
    fb2k::inMainThread([name = device_name_] {
      if (const std::string_view why = restart_stream_in_place(); !why.empty()) {
        const std::string said = std::format(
            "\"{}\" could not be given its stream again where it stopped ({}): stop and play again "
            "to go on",
            name, why);
        log(LogLevel::Info, "{}", said);
        VideoBoard::instance().add_event(said);
      }
    });
  }

  // A stream the device had been reading and lost is given anew from where the device was, as a stuck
  // one is (restart_stream_in_place): what the error's "Play again" would do, within the bound of
  // stall_rules::worth_a_new_stream. Past that, or when a new stream could not be made, the cast ends
  // with the error as before. One it never read (a firewall, a route) is said at once.
  [[nodiscard]] bool lost_stream_given_again(const Segment& current, const MediaSnapshot& media) {
    constexpr std::chrono::seconds kRestartComes{10};  // the new stream's flush is due well within this
    const auto now = std::chrono::steady_clock::now();
    if (lost_try_ && lost_try_->load_id == current.load_id) {
      return !lost_try_->failed->load() && now - lost_try_->at < kRestartComes;
    }
    const bool window = lost_try_ && now - lost_try_->first_at < stall_rules::kNextTryAfter;
    const std::size_t given = window ? lost_try_->given : 0;
    const auto first_at = window ? lost_try_->first_at : now;
    if (!stall_rules::worth_a_new_stream(given, now - first_at)) {
      return false;
    }
    lost_try_ = LostTry{.load_id = current.load_id,
                        .first_at = first_at,
                        .at = now,
                        .given = given + 1,
                        .failed = std::make_shared<std::atomic<bool>>(false)};
    log(LogLevel::Info, "\"{}\" lost its stream at {:.1f} s ({}): a new stream from there", device_name_,
        media.position_seconds, media.load_failed ? "its load failed" : "it stopped with an error");
    const std::string event =
        std::format("Lost the stream at {:.1f} s: a new one from there", media.position_seconds);
    StatusBoard::instance().add_event(event);
    VideoBoard::instance().add_event(event);
    fb2k::inMainThread([name = device_name_, failed = lost_try_->failed] {
      if (const std::string_view why = restart_stream_in_place(); !why.empty()) {
        failed->store(true);
        log(LogLevel::Info, "\"{}\" could not be given a new stream ({})", name, why);
      }
    });
    return true;
  }

  // The configured send interval, limited so that it cannot starve the device or
  // outgrow our own buffer: at most a quarter of the lead (each send lets the
  // device's buffer sag by one interval) and half of the buffer that has to
  // collect a whole send.
  [[nodiscard]] std::uint32_t send_interval_ms() const {
    constexpr double kMillisecondsPerSecond = 1000.0;
    constexpr std::uint32_t kLeadShare = 4;
    constexpr std::uint32_t kFloorMs = 10;
    const auto buffer_ms = static_cast<std::uint32_t>(buffer_seconds_ * kMillisecondsPerSecond);
    const std::uint32_t lead_ms = settings::lead_ms();
    std::uint32_t limit = buffer_ms / 2;
    if (lead_ms != 0) {
      limit = std::min(limit, lead_ms / kLeadShare);
    }
    return std::min(settings::send_interval_ms(), std::max(limit, kFloorMs));
  }

  // Opens a new HTTP stream and prepares the request that tells the device about it.
  // How the stream's sound is shed (audio rate shedding: settings::SoundFormat), told in the log
  // and kept for the live figures (shed_note_). With variable blocks (the setting, whether it sheds
  // yet or not: turning the shed on later changes only its blocks) the frames are numbered by their
  // samples, which FFmpeg reads under 2^31: a stream that gets near is renewed (renew_before_the_limit).
  //
  // Unlisted test switches: sound_keep_bits N keeps at most N bits a sample (BitShed, 512-frame
  // blocks); sound_shed_steps_s N steps the shed's level from 0 up to the deepest and back, a step
  // every N s (every level heard in one stream); with variable blocks, sound_shed_toggle_s N turns the
  // shed off and on in turns of N s; sound_first_sample_s N numbers the frames from N s short of 2^31
  // samples, where FFmpeg stops reading sample numbers (fixed blocks: from the frame that sample falls
  // in), to see what a device does there without playing for 12 hours.
  // Variable blocks number their frames by samples, and FFmpeg (the devices' decoder) reads numbers
  // under 2^31 only (13.5 h at 44.1 kHz, 3.1 h at 192 kHz; measured on a device: it stalls there). A
  // stream that comes within two minutes of it is started again in place, once.
  void renew_before_the_limit(const PcmStream& stream) {
    constexpr std::uint64_t kNumberLimit = std::uint64_t{1} << 31U;
    constexpr std::uint64_t kMarginSeconds = 120;
    if (renewal_asked_ || !stream.shed().variable_blocks) {
      return;
    }
    const std::uint64_t numbered = stream.shed().first_sample + stream.frames_written();
    if (numbered + (kMarginSeconds * format_.sample_rate) < kNumberLimit) {
      return;
    }
    renewal_asked_ = true;
    log(LogLevel::Info, "output: the stream's samples near 2^31 (variable blocks): a new stream");
    StatusBoard::instance().add_event("variable blocks: the stream renewed before 2^31 samples");
    fb2k::inMainThread([] { restart_stream_in_place(); });
  }

  // The test switches that move the shed's level within the stream: stepped (`steps` s a step), or with
  // variable blocks off and on (`toggle` s each).
  void move_level_for_tests(sound::Shed& shed, std::uint32_t steps, std::uint32_t toggle) {
    if (steps != 0 && shed.level != 0) {
      shed.step_every = steps * format_.sample_rate;
      shed_note_ = std::format("{}{} 0 to {} and back, a step every {} s (sound_shed_steps_s)", shed_note_,
                               shed_note_.empty() ? "Level" : "; level", shed.level, steps);
    } else if (toggle != 0 && shed.variable_blocks) {
      shed.shed_every = toggle * format_.sample_rate;
      shed_note_ = std::format("{}{} off and on every {} s (sound_shed_toggle_s)", shed_note_,
                               shed_note_.empty() ? "Shed" : "; shed", toggle);
    }
  }

  [[nodiscard]] sound::Shed sound_shed(const settings::SoundFormat& sound) {
    shed_note_.clear();
    if (!flac_in_use_) {
      return {};
    }
    const fb2k::configStore::ptr store = fb2k::configStore::get();
    static constexpr std::int64_t kMostSeconds = 3600;
    const auto seconds_of = [&store](const char* key) {
      return static_cast<std::uint32_t>(
          std::clamp<std::int64_t>(store->getConfigInt(key, 0), 0, kMostSeconds));
    };
    sound::Shed shed{
        .tuning = {.top_hz = sound.shed_top_hz, .shaped = sound.shed_shaped, .follows = sound.shed_follows}};
    shed.keep_bits = static_cast<std::uint8_t>(std::clamp<std::int64_t>(
        store->getConfigInt("foo_out_chromecast.sound_keep_bits", 0), 0, format_.bits_per_sample));
    // Auto sheds nothing yet (its rate controller is to come): lossless in long blocks, as Off.
    if (sound.rate_shed == settings::RateShed::Force) {
      shed.level = static_cast<std::uint8_t>(sound.shed_deepest);
      shed.keep_bits = 0;
    }
    constexpr std::uint64_t kNumberLimit = std::uint64_t{1} << 31U;  // FFmpeg reads sample numbers under it
    // (Fixed blocks too, lossless or shed: their frames numbered from the one that sample falls in.)
    const std::uint32_t first_short = seconds_of("foo_out_chromecast.sound_first_sample_s");
    if (first_short != 0) {
      shed.first_sample = kNumberLimit - (std::uint64_t{first_short} * format_.sample_rate);
      shed_note_ = std::format("Numbered from {} s short of 2^31 (sound_first_sample_s)", first_short);
      log(LogLevel::Info, "output: the sound's frames numbered from {} s short of 2^31 samples", first_short);
    }
    // (The test switch that keeps bits alone stays in fixed short blocks.)
    shed.variable_blocks = sound.variable_blocks && (shed.level != 0 || shed.keep_bits == 0);
    if (!shed.on()) {
      if (shed.variable_blocks) {
        log(LogLevel::Info, "output: lossless in variable blocks (long while nothing is shed)");
      }
      return shed;
    }
    move_level_for_tests(shed, seconds_of("foo_out_chromecast.sound_shed_steps_s"),
                         seconds_of("foo_out_chromecast.sound_shed_toggle_s"));
    if (shed.level != 0) {
      log(LogLevel::Info, "output: audio rate shedding forced, level {} of {}, top {} Hz{}, {} blocks{}{}",
          shed.level, sound::AdaptiveShed::kLevels, shed.tuning.top_hz,
          shed.tuning.shaped ? "" : ", noise flat", shed.variable_blocks ? "variable" : "512-frame",
          shed_note_.empty() ? "" : "; ", shed_note_);
    } else {
      log(LogLevel::Info,
          "output: the sound kept to at most {} bits a sample, in 512-frame blocks (sound_keep_bits)",
          std::max<unsigned>(shed.keep_bits, sound::BitShed::kLeastKept));
    }
    return shed;
  }

  void start_segment(RequestKind kind) {
    constexpr std::uint64_t kMillisecondsPerSecond = 1000;
    // How much the device must have been handed before it is told to play (see
    // release_start_hold). (Unlisted, for finding the least that starts cleanly.)
    constexpr std::int64_t kStartMs = 2000;
    constexpr std::int64_t kLeastStartMs = 200;
    constexpr std::int64_t kMostStartMs = 5000;
    start_ms_ = static_cast<std::uint64_t>(std::clamp<std::int64_t>(
        fb2k::configStore::get()->getConfigInt("foo_out_chromecast.start_ms", kStartMs), kLeastStartMs,
        kMostStartMs));
    constexpr std::int64_t kMostStartBytes = 20'000'000;
    set_start_bytes_ = static_cast<std::uint64_t>(std::clamp<std::int64_t>(
        fb2k::configStore::get()->getConfigInt("foo_out_chromecast.start_bytes",
                                               static_cast<std::int64_t>(start_rules::kPictureStartBytes)),
        0, kMostStartBytes));
    // Or more, on a device that stalled right after a start of late (watch_start). (Unlisted, to find
    // out what a device wants: start_step_up 0 tells such a stall but waits as set.)
    step_up_on_ = fb2k::configStore::get()->getConfigInt("foo_out_chromecast.start_step_up", 1) != 0;
    start_bytes_ = step_up_on_ ? link_->start_bytes(set_start_bytes_) : set_start_bytes_;
    if (kind == RequestKind::Load) {
      start_watch_.reset();
    }
    // A start's filler (plan_start_filler), sent once 200 ms of the sound and the picture are through:
    // the best of 0, 200 and 1000 ms on the Chromecast Ultra (at 0, before any fragment, starts stalled).
    // (Unlisted: start_filler 0 turns it off.)
    constexpr std::int64_t kFillerAfterMs = 200;
    constexpr std::int64_t kMostFillerAfterMs = 5000;
    filler_on_ = fb2k::configStore::get()->getConfigInt("foo_out_chromecast.start_filler", 1) != 0;
    filler_after_ms_ = static_cast<std::uint64_t>(std::clamp<std::int64_t>(
        fb2k::configStore::get()->getConfigInt("foo_out_chromecast.start_filler_after_ms", kFillerAfterMs), 0,
        kMostFillerAfterMs));
    // Start with the depth this link has needed lately, not just the configured one -
    // and, for a stream that begins playback anew (a start, a seek, a skip), short of
    // it: see ramped_lead().
    lead_target_ms_ = lead_for(link_->worst_ms());
    steady_since_.reset();
    ramping_ = kind == RequestKind::Load;
    lead_ms_ = ramped_lead(lead_target_ms_);
    const std::uint64_t lead_frames =
        (std::uint64_t{lead_ms_} * format_.sample_rate) / kMillisecondsPerSecond;
    // What this stream really runs with, for the trace (see trace_levels).
    constexpr double kMillisecondsPerSecondReal = 1000.0;
    in_use_ = trace::StreamConfig{
        .sample_rate = format_.sample_rate,
        .bits_per_sample = format_.bits_per_sample,
        .buffer_ms = static_cast<std::uint32_t>(buffer_seconds_ * kMillisecondsPerSecondReal),
        .lead_ms = lead_ms_,
        .send_interval_ms = send_interval_ms(),
        .position_check_s = position_check_seconds_,
        .attenuation_db = settings::stream_attenuation_db(),
        .device_volume = device_volume_,
        .per_track = per_track_};
    flac_in_use_ = settings::stream_flac();
    sound_in_use_ = settings::sound_format();
    std::shared_ptr<video::VideoFrames> picture = begin_picture();
    const sound::Shed shed = sound_shed(sound_in_use_);
    renewal_asked_ = false;
    Segment segment;
    segment.stream = std::make_shared<PcmStream>(
        format_,
        PcmStream::Options{.capacity_frames = capacity_frames(),
                           .lead_frames = static_cast<std::size_t>(lead_frames),
                           .send_interval = std::chrono::milliseconds(send_interval_ms()),
                           .extensible_header = false,
                           .flac = settings::stream_flac(),
                           .picture_bounds_buffering = buffering_with_picture_,
                           .shed = shed},
        std::move(picture));
    if (wake_on_demand_) {
      segment.stream->wake_on_delivery(update_wake_);
    }
    segment.stream->set_paused(paused_);
    if (kind != RequestKind::Load) {
      segment.stream->wait_to_play();  // fetched ahead of its turn; paced once it plays
    }
    segment.path = server_->publish(segment.stream);
    if (segment.path.empty()) {
      throw pfc::exception("Chromecast: cannot publish the audio stream");
    }
    segment.load_id = next_load_id();
    // The cover's URL is known at once even if the picture is still being looked
    // up (the server answers the device when it is ready), so nothing here waits.
    segment.cover_art = cover_art_;

    LoadRequest request;
    request.load_id = segment.load_id;
    request.http_port = server_->port();
    request.path = segment.path;
    request.content_type = std::string(segment.stream->content_type());
    request.title = title_.empty() ? std::string("foobar2000") : title_;
    request.artist = artist_;
    request.album = album_;
    request.image_path = cover_art_ ? cover_art_->path() : std::string();
    // Only a stream that starts exactly at a track boundary is known to run for the
    // track's whole length.
    request.duration_seconds = kind == RequestKind::Enqueue ? track_seconds_ : 0.0;
    // (Unlisted, to find out: 1 - the stream is told to the device as live.)
    request.live = fb2k::configStore::get()->getConfigInt("foo_out_chromecast.stream_live", 0) != 0;
    segments_.push_back(std::move(segment));
    const bool skip = std::exchange(skipped_, false);
    if (kind == RequestKind::Enqueue) {
      session_->enqueue(std::move(request));
    } else if (kind == RequestKind::TakeOver) {
      // After a restart of foobar2000: behind what the device still plays, if it does (the
      // session finds out); it plays that out and moves on to this by itself.
      request.after_playing = true;
      session_->set_paused(paused_);
      session_->load(std::move(request));
    } else if (skip && settings::skip_in_queue()) {
      // A skip: played as an item of the device's playing queue, at once (the
      // session falls back to a load if no media session is open).
      request.in_queue = true;
      session_->load(std::move(request));
    } else {
      // Loaded paused, and started by release_start_hold() once it has something
      // to play: see there. (Unlisted, to find out: 1 - the device is left to begin by
      // its own rule, loaded to play at once.)
      if (fb2k::configStore::get()->getConfigInt("foo_out_chromecast.start_autoplay", 0) != 0) {
        session_->set_paused(paused_);
        session_->load(std::move(request));
        return;
      }
      start_hold_ = std::chrono::steady_clock::now();
      hold_looks_ = {};
      segments_.back().stream->keep_with_picture();  // until it is told to play
      plan_start_filler(*segments_.back().stream);
      session_->set_paused(true);
      session_->load(std::move(request));
    }
  }

  // A device told to play at once starts on the first few bytes, runs dry and stops
  // to buffer again - measured on a real device, one to two seconds of silence
  // right after the start, in five of seven starts from a slow source. So a fresh
  // stream is loaded paused and told to play once this much of it has been sent - of
  // its sound, and of its picture if it has one (the device buffers a paused stream
  // all the same). A fast source gets there in
  // milliseconds; a slow one starts a little later, but once. The time limit keeps a
  // source that cannot deliver even that from holding the start for long.
  void release_start_hold(bool now, std::optional<std::chrono::steady_clock::time_point> started_again) {
    constexpr std::uint64_t kMillisecondsPerSecond = 1000;
    constexpr std::chrono::seconds kLongestHold{5};
    if (!start_hold_) {
      return;
    }
    const auto looked = std::chrono::steady_clock::now();
    const auto held = looked - *start_hold_;
    hold_looks_.count += 1;
    hold_looks_.longest_gap =
        std::max(hold_looks_.longest_gap, looked - hold_looks_.last.value_or(*start_hold_));
    hold_looks_.last = looked;
    // What has been delivered, acknowledged by the device - not what was put into a fragment, nor what
    // Windows has taken to send (with a large send buffer, long before the device has it): with
    // a picture a fragment is megabytes at a start and half a second on its way. And
    // with a picture, as much of the picture too. At a start the sound comes in a rush
    // and the picture is made behind it, and the sound never waits for the picture in
    // the stream: released on the sound alone, the device was told to play holding
    // 2.6 s of sound and 1.3 s of picture (the next fragment, 1.8 MB, still on its
    // way), played a third of a second and stopped to buffer - in half of the starts
    // at 1080p60 (measured on a Chromecast Ultra, 2026-11-30).
    const PcmStream::Delivered delivered =
        segments_.empty() ? PcmStream::Delivered{} : segments_.front().stream->delivered();
    const std::uint64_t sent_ms = (delivered.sound_frames * kMillisecondsPerSecond) / format_.sample_rate;
    start_rules::Delivered so_far{.sound_ms = sent_ms, .picture_ms = std::nullopt, .bytes = delivered.bytes};
    std::optional<start_rules::Made> made;
    if (const std::shared_ptr<video::VideoFrames>& frames =
            segments_.empty() ? nullptr : segments_.front().stream->video();
        frames != nullptr && frames->frames_per_second() != 0) {
      so_far.picture_ms = (delivered.picture_frames * kMillisecondsPerSecond) / frames->frames_per_second();
      // And as far as it has been made, sent or not (start_rules::kPictureMarginMs).
      made = start_rules::Made{
          .picture_ms = (frames->decided_through() * kMillisecondsPerSecond) / frames->frames_per_second(),
          .sound_written_ms =
              (segments_.front().stream->frames_written() * kMillisecondsPerSecond) / format_.sample_rate};
    }
    // The longest hold counts from the start, or from when the device turned it down and it was made
    // again (CastSession: cast::worth_starting_again) - then that start gets its whole wait too.
    const auto waited = looked - std::max(*start_hold_, started_again.value_or(*start_hold_));
    const bool enough = start_rules::enough_to_play(so_far, start_ms_, start_bytes_, made);
    if (!now && !enough && waited < kLongestHold) {
      return;
    }
    const std::chrono::steady_clock::time_point began = *start_hold_;
    start_hold_.reset();
    tell_start_hold(began, held);
    session_->set_paused(paused_);
    // Told to play on what its rules ask, with a picture: watched for a stop to buffer right after.
    if (enough && !now && !paused_ && so_far.picture_ms && start_bytes_ != 0) {
      start_watch_ = StartWatch{.load_id = segments_.front().load_id, .told = looked, .had = delivered.bytes};
    }
    // What it was sent while held is its lead; from here it is paced as it plays.
    segments_.front().stream->restart_clock();
    trace::start_released(
        static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(held).count()),
        static_cast<std::uint32_t>(sent_ms));
  }

  // A picture too plain to be large: what it lacks of the bytes the device waits for is sent in a box it
  // skips, after this much of the sound and the picture has gone - while the rest of the rule is still
  // waited for, so that its time on the way is that wait's (PcmStream::plan_filler; the sender sends it
  // the moment it is due). The start is let go by the rule as ever. (Unlisted: start_filler,
  // start_filler_after_ms.)
  void plan_start_filler(PcmStream& stream) const {
    constexpr std::uint64_t kMillisecondsPerSecond = 1000;
    constexpr std::uint64_t kMargin = std::uint64_t{64} * 1024;  // past the rule, not at it
    const std::shared_ptr<video::VideoFrames>& frames = stream.video();
    if (!filler_on_ || start_bytes_ == 0 || frames == nullptr || frames->frames_per_second() == 0) {
      return;
    }
    stream.plan_filler(
        {.bytes = start_bytes_ + kMargin,
         .after_sound = (filler_after_ms_ * format_.sample_rate) / kMillisecondsPerSecond,
         .after_picture = (filler_after_ms_ * frames->frames_per_second()) / kMillisecondsPerSecond});
  }

  // As the start is let go: how long, how often it was looked at, and the filler it was given, if any:
  // how much, and when it was on its way and through.
  void tell_start_hold(std::chrono::steady_clock::time_point began,
                       std::chrono::steady_clock::duration held) {
    using std::chrono::duration_cast;
    using std::chrono::milliseconds;
    const auto ms = [](std::chrono::steady_clock::duration span) {
      return duration_cast<milliseconds>(span).count();
    };
    std::string line = std::format("Start: held {} ms, looked at {} times, at most {} ms apart", ms(held),
                                   hold_looks_.count, ms(hold_looks_.longest_gap));
    if (start_bytes_ > set_start_bytes_ && set_start_bytes_ != 0) {
      constexpr double kMegabyte = 1e6;
      line += std::format(
          "; waited for {:.2f} MB, not {:.2f} MB: the device stopped to buffer after a start of late",
          static_cast<double>(start_bytes_) / kMegabyte, static_cast<double>(set_start_bytes_) / kMegabyte);
    }
    if (const PcmStream::FillerReport filler =
            segments_.empty() ? PcmStream::FillerReport{} : segments_.front().stream->filler_report();
        filler.bytes != 0) {
      constexpr double kMegabyte = 1e6;
      constexpr std::uint64_t kMillisecondsPerSecond = 1000;
      constexpr std::uint32_t kKilobyteBytes = 1024;
      const std::uint32_t rate = segments_.front().stream->video()->frames_per_second();
      const auto since = [&](const std::optional<std::chrono::steady_clock::time_point>& at) {
        return at ? std::to_string(ms(*at - began)) : std::string("-");
      };
      line += std::format(
          "; {:.2f} MB of filler for a stream of {:.2f} MB ({} ms of sound, {} ms of picture) sent {} to {} "
          "ms "
          "into it",
          static_cast<double>(filler.bytes) / kMegabyte, static_cast<double>(filler.had.bytes) / kMegabyte,
          (filler.had.sound_frames * kMillisecondsPerSecond) / format_.sample_rate,
          rate == 0 ? 0 : (filler.had.picture_frames * kMillisecondsPerSecond) / rate, since(filler.began),
          since(filler.ended));
      if (const PcmStream::FillerNet& net = filler.net; net.before && net.after) {
        // While it went: what held the sending up - this side (its send buffer), the device's window,
        // or congestion - and when the device had all of it.
        line += std::format(
            "; held up by this side {} ms, by the device's window {} ms ({} KB), by congestion {} ms; "
            "round trip {} us; all of it acknowledged {} ms into it; {} bytes sent again",
            net.after->sender_limited_ms - net.before->sender_limited_ms,
            net.after->receiver_limited_ms - net.before->receiver_limited_ms,
            net.after->peer_window / kKilobyteBytes,
            net.after->network_limited_ms - net.before->network_limited_ms, net.after->rtt_us,
            since(filler.acknowledged), net.after->bytes_retransmitted - net.before->bytes_retransmitted);
      }
    }
    VideoBoard::instance().add_event(line);
  }

  // As a stream is let go: whether its connection's congestion window shrank across the pauses of
  // paced sending (Windows may start a window again after a connection sat idle), which a refill
  // after a stall would pay for.
  static void tell_pause_windows(const PcmStream& stream) noexcept {
    const PcmStream::PauseWindows windows = stream.pause_windows();
    if (windows.shrunk == 0) {
      return;
    }
    try {
      VideoBoard::instance().add_event(
          std::format("Stream: {} sends after a pause, the congestion window halved or less across {} of "
                      "them (to as little as {} KB, from up to {} KB)",
                      windows.sends, windows.shrunk, windows.least_kb, windows.from_kb));
    } catch (...) {  // NOLINT(bugprone-empty-catch): a line not told; streams are let go in teardown
    }
  }

  // Forgets streams the device has finished: once it reports playing a later one,
  // everything before that has been played out.
  void retire_played_segments(std::uint64_t playing_load_id) {
    const auto playing = std::ranges::find_if(
        segments_, [playing_load_id](const Segment& segment) { return segment.load_id == playing_load_id; });
    if (playing == segments_.end()) {
      return;
    }
    while (segments_.begin() != playing && segments_.size() > 1) {
      tell_pause_windows(*segments_.front().stream);
      server_->withdraw(segments_.front().path);
      segments_.pop_front();
    }
  }

  // Called once the device has been told to load `stream`. A Cast device pulls its
  // audio from this computer; if it never connects, playback would sit there
  // forever with nothing to explain why. The usual cause is Windows Firewall:
  // foobar2000 is typically allowed on Private networks only, so a home network
  // that Windows has classified as Public silently drops the device's request.
  // Counted from the device's answer to the load: one it has not answered (sent again by the session,
  // cast::worth_loading_again) was never told to play from its side - nor is a firewall the reason.
  void check_stream_was_fetched(const PcmStream& stream, const MediaSnapshot& media) {
    if (paused_ || stream.has_had_reader() || !media.acknowledged) {
      load_announced_.reset();
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!load_announced_) {
      load_announced_ = now;
      return;
    }
    if (now - *load_announced_ < kFetchTimeout) {
      return;
    }
    throw pfc::exception(("Chromecast \"" + device_name_ +
                          "\" was told to play but never connected to this computer to fetch the audio "
                          "(TCP port " +
                          std::to_string(server_->port()) +
                          "). Windows Firewall is most likely blocking it. Either set this network to "
                          "Private (Settings > Network & Internet > your network > Network profile type), "
                          "or allow foobar2000 through the firewall on Public networks.")
                             .c_str());
  }

  // Ends every stream immediately (seek, manual track change, format change, stop).
  // The picture for a stream that is about to start: the queue its frames will
  // arrive in, or nothing if no picture is to be sent - it is switched off, no
  // visualiser is chosen, it failed on this device, or the sound has more than two
  // channels (the sound in a video stream is FLAC, which here carries two).
  [[nodiscard]] std::shared_ptr<video::VideoFrames> begin_picture() {
    constexpr std::uint16_t kMostChannels = 2;
    const GUID visualiser = visualizers::in_use();
    std::string_view why_not;
    if (!video_settings::send_picture()) {
      why_not = "not sent: switched off";
    } else if (no_screen_) {
      why_not = "not sent: this device has no screen (it says so: sound alone)";
    } else if (visualiser == pfc::guid_null) {
      why_not = "not sent: no visualizer chosen, and foobar2000's Spectrum is not installed";
    } else if (visualizers::disabled(visualiser)) {
      why_not = "not sent: this visualizer is disabled (Render > Visualizers)";
    } else if (format_.channels > kMostChannels) {
      why_not = "not sent: more than two channels";
    }
    // A pipeline that failed is never given another stream: it is replaced.
    // As kept, an "Auto" level made this device's (core/cast/device_levels.h).
    const settings::PictureFormat format = format_for(visualiser);
    if (why_not.empty() &&
        video_settings::picture_failed_on(device_key_, picture_named(visualiser, format))) {
      why_not =
          "not sent: it failed on this device with this visualizer and format; choose another, or turn "
          "the switch off and on, to retry";
    }
    if (!why_not.empty()) {
      picture_.reset();
      picture_sent_ = false;
      note_picture_decision(why_not);
      return nullptr;
    }
    const bool on_demand = settings::picture_on_demand();
    bool kept = false;
    if (picture_ == nullptr) {
      // The one kept from the output before this (a stop, and a start again), if it fits.
      picture_ = PictureKeeper::instance().take(
          {.visualiser = visualiser, .format = format, .on_demand = on_demand});
      if (picture_ != nullptr) {
        kept = true;
        picture_visualiser_ = visualiser;
        picture_format_ = format;
        picture_on_demand_ = on_demand;
        picture_failure_told_ = false;
        picture_->set_track(track_);
      }
    }
    const bool fresh = picture_ == nullptr || picture_->failed() || picture_->resting() ||
                       picture_visualiser_ != visualiser || !(picture_format_ == format) ||
                       picture_on_demand_ != on_demand;
    if (fresh) {
      picture_.reset();  // the old one first: its thread ends before the new one starts
      picture_ = std::make_unique<VideoPipeline>(VideoPipeline::from(visualiser, format));
      picture_visualiser_ = visualiser;
      picture_format_ = format;
      picture_on_demand_ = on_demand;
      picture_failure_told_ = false;
      picture_->set_track(track_);
    }
    std::string decision = "sent: picture continues";
    if (fresh) {
      decision = "sent: picture started";
    } else if (kept) {
      decision = "sent: picture kept from before the stop";
    }
    if (format.hevc && !format.ten_bit && settings::picture_format().ten_bit) {
      decision += ", 8-bit: 10-bit failed on this device";  // (format_for)
    }
    note_picture_decision(decision);
    // After a seek the stream starts where the seek went (for the picture's elapsed time).
    constexpr std::chrono::milliseconds kSeekJustNow{3000};
    const double start = recent_seek(track_, kSeekJustNow).value_or(0.0);
    std::shared_ptr<video::VideoFrames> frames =
        picture_->begin_stream(format_.sample_rate, format_.channels, start);
    if (frames == nullptr) {
      // It came to rest just now: a fresh one takes the stream.
      picture_.reset();
      picture_ = std::make_unique<VideoPipeline>(VideoPipeline::from(visualiser, format));
      picture_->set_track(track_);
      frames = picture_->begin_stream(format_.sample_rate, format_.channels, start);
    }
    picture_sent_ = frames != nullptr;
    if (picture_ != nullptr) {
      picture_->set_lead(lead_target_ms_);
    }
    return frames;
  }

  // Each stream's decision goes to the Video page and to the trace; a change of
  // decision also to the console.
  void note_picture_decision(std::string_view decision) {
    trace::picture_decision(device_name_, decision);
    if (decision != last_picture_decision_) {
      last_picture_decision_ = decision;
      VideoBoard::instance().add_event(device_name_ + ": " + std::string(decision));
      log(LogLevel::Info, "picture for \"{}\": {}", device_name_, decision);
    }
  }

  // A picture that cannot be made must not cost the sound: the stream goes on
  // without it, and this device gets no picture until the switch is turned on again.
  // A visualizer and a format as one text: what a picture's failure on a device is
  // noted with (video_settings.h), so that another of either is another try.
  [[nodiscard]] static std::string picture_named(const GUID& visualiser,
                                                 const settings::PictureFormat& format) {
    return std::format("{} {}x{} {} {}{} {} kbit/s rate {} quality {}", pfc::print_guid(visualiser).c_str(),
                       format.width, format.height, format.frames_per_second, format.hevc ? "HEVC" : "H.264",
                       format.hevc && format.ten_bit ? " 10-bit" : "", format.kbps,
                       static_cast<int>(format.rate), format.quality);
  }

  void watch_picture() {
    if (picture_ == nullptr || !picture_->failed() || picture_failure_told_) {
      return;
    }
    picture_failure_told_ = true;
    video_settings::note_picture_failed_on(device_key_, picture_named(picture_visualiser_, picture_format_));
    last_picture_decision_.clear();
    StatusBoard::instance().add_event("Picture stopped (" + picture_->problem() +
                                      "); sound continues without it");
    log(LogLevel::Info,
        "the picture for \"{}\" stopped: {}. Sound continues; no picture is sent to this device until it is "
        "turned on again.",
        device_name_, picture_->problem());
  }

  // What dropping the streams throws away: everything handed over that the device has
  // not played yet - what it holds ahead, and what was still on the way to it. (The
  // price of a seek, a skip or a stop: said, so that it can be seen and brought down.)
  void note_dropped() noexcept {
    if (format_.sample_rate == 0) {
      return;
    }
    try {
      const Dropped dropped = measure_dropped();
      VideoBoard::instance().add_event(std::format(
          "Dropped with the stream: {:.1f} s of sound{} made and not yet played;{}", dropped.sound,
          picture_sent_ ? std::format(" and {:.1f} s of picture", dropped.picture) : std::string(),
          dropped.detail));
      StatusBoard::instance().add_drop(dropped.sound, dropped.picture);
      stream_log().drop(dropped.sound, dropped.picture, lead_ms_, last_device_ms_);
      // NOLINTNEXTLINE(bugprone-empty-catch): a note only; the streams are dropped all the same
    } catch (const std::exception&) {
    }
  }

  void drop_streams() {
    if (picture_) {
      picture_->end_streams();
    }
    boundary_pending_ = false;
    load_announced_.reset();
    start_hold_.reset();  // the next fresh stream starts its own
    if (segments_.empty()) {
      return;
    }
    note_dropped();
    for (const Segment& segment : segments_) {
      tell_pause_windows(*segment.stream);
      segment.stream->abort();
      server_->withdraw(segment.path);
    }
    segments_.clear();
    session_->unload();
  }

  // What dropping the streams throws away (waste.h), from its own inputs: of the stream
  // playing, the sound and picture made past the device's position; of those behind it,
  // all; those before it are played out. Where the device's position cannot be placed
  // on one of ours (no status for that load yet), only what is certain counts - what
  // had not been sent - and the drop says so (0.0.83 counted every stream whole then:
  // 45-154 s thrown away a drop with a 3 s lead, measured 2026-12-04). `detail` gives
  // each stream's figures, so that any drop's sum can be checked.
  struct Dropped {
    double sound = 0.0;
    double picture = 0.0;
    std::string detail;
  };
  [[nodiscard]] Dropped measure_dropped() const {
    const MediaSnapshot media = session_->media();
    const Segment* current = find_segment(media.load_id);
    const bool placed = current != nullptr && media.acknowledged;
    const auto rate = static_cast<double>(format_.sample_rate);
    Dropped out;
    bool reached = !placed;  // (not placed: every stream, from what it sent)
    for (const Segment& segment : segments_) {
      reached = reached || &segment == current;
      if (!reached) {
        continue;  // before the one playing: played out
      }
      const std::uint64_t written = segment.stream->frames_written();
      const std::uint64_t sent = std::min(segment.stream->frames_read(), written);
      std::uint64_t from = 0;  // the first frame of its sound not played
      if (!placed) {
        from = sent;
      } else if (&segment == current) {
        from = written - unplayed_frames(segment, media);
      }
      out.sound += static_cast<double>(written - std::min(written, from)) / rate;
      const std::shared_ptr<video::VideoFrames>& video = segment.stream->video();
      if (video != nullptr) {
        out.picture += waste::picture_unplayed_seconds(video->next_number(), from, format_.sample_rate,
                                                       video->frames_per_second());
      }
      out.detail += std::format(" {}{:.1f} s written, {:.1f} s sent, from {:.1f} s{};",
                                &segment == current ? "playing: " : "", static_cast<double>(written) / rate,
                                static_cast<double>(sent) / rate, static_cast<double>(from) / rate,
                                video != nullptr ? std::format(", picture made to {:.1f} s",
                                                               static_cast<double>(video->next_number()) /
                                                                   video->frames_per_second())
                                                 : std::string());
    }
    // Where the device is now, as the sums above place it, not its last report: in steady
    // playback that is up to a status poll old (it read 4.6 s with the device at 24.5 s).
    const auto now = std::chrono::steady_clock::now();
    out.detail += placed ? std::format(" the device at {:.1f} s (last told {:.1f} s ago)",
                                       device_seconds(*current, media, now),
                                       std::chrono::duration<double>(now - media.position_time).count())
                         : std::string(" the device's position not placed: only what was not sent counted");
    return out;
  }

  // Once a second while playing: counted, and each minute's delivery delays logged
  // (stream_log.h: what lead the network needs, over real listening).
  void note_second(std::optional<std::uint32_t> delay, std::uint32_t queued_ms, std::uint32_t device_ms) {
    constexpr std::uint32_t kMostDelay = 1U << 30U;
    last_device_ms_ = device_ms;
    StatusBoard::instance().add_played_second();
    minute_delays_.at(minute_seconds_++) =
        delay ? static_cast<std::int32_t>(std::min(*delay, kMostDelay)) : std::int32_t{-1};
    if (minute_seconds_ == minute_delays_.size()) {
      stream_log().minute(lead_ms_, device_ms, queued_ms, minute_delays_);
      minute_seconds_ = 0;
    }
  }

  const double buffer_seconds_;
  std::chrono::steady_clock::time_point last_level_trace_;
  // Between the seconds (trace_levels): when the stages were last looked at, the lowest and highest on
  // the device since the last second, and whether a stop too short for the device's reports was told.
  std::chrono::steady_clock::time_point stage_looked_;
  std::uint64_t stage_low_ = UINT64_MAX;
  std::uint64_t stage_high_ = 0;
  bool stopped_unseen_ = false;
  std::optional<std::chrono::steady_clock::time_point> stall_started_;
  std::uint64_t stalls_load_ = 0;  // the load whose stalls are counted (tell_untold_stalls)
  std::uint16_t stalls_told_ = 0;  // of them, told
  // A start just told to play, watched for a stop to buffer right after (watch_start).
  struct StartWatch {
    std::uint64_t load_id = 0;
    std::chrono::steady_clock::time_point told;
    std::uint64_t had = 0;  // bytes delivered when it was told
    bool playing = false;   // the device has said it plays since
  };
  std::optional<StartWatch> start_watch_;
  stall_rules::StuckWatch stuck_watch_;
  trace::StreamConfig in_use_;
  unsigned level_traces_ = 0;
  std::uint32_t position_check_seconds_ = 0;
  const unsigned bits_per_sample_;
  // Re-read by refresh_settings() whenever a fresh stream starts.
  bool device_volume_ = false;
  // true: a new stream per track, so the device's screen follows the track.
  // false: one continuous stream, gapless, with the screen fixed at its first track.
  bool per_track_ = false;
  bool no_screen_ = false;  // the device says it has no screen (DeviceInfo::capabilities)
  bool settings_logged_ = false;
  // foobar2000's volume as last set, in dB.
  double volume_decibels_ = 0.0;
  std::string device_name_;
  std::string device_model_;  // as it advertises itself ("Chromecast Ultra")
  std::string device_key_;    // the device's identifier as text, for per-device settings
  // The picture sent with the sound, when there is one.
  std::unique_ptr<VideoPipeline> picture_;
  GUID picture_visualiser_{};
  bool picture_failure_told_ = false;
  std::string last_picture_decision_;

  std::shared_ptr<StreamServer> server_;
  std::unique_ptr<CastSession> session_;
  SessionKeeper::Key session_key_;
  std::shared_ptr<DeviceVolume> volume_;
  std::shared_ptr<LinkProfile> link_;
  std::uint32_t lead_ms_ = 0;         // the lead the current stream runs with
  std::uint32_t last_device_ms_ = 0;  // the device's buffer at the last second played
  static constexpr std::size_t kSecondsPerMinute = 60;
  std::array<std::int32_t, kSecondsPerMinute>
      minute_delays_{};  // each second's worst delivery delay (-1: none)
  std::size_t minute_seconds_ = 0;
  std::uint32_t lead_target_ms_ = 0;  // and the one it is to have (see ramped_lead)
  bool ramping_ = false;              // the stream began shallow and is deepening
  std::optional<std::chrono::steady_clock::time_point> steady_since_;  // playing, measured once a second
  std::uint64_t start_ms_ = 0;         // what must be delivered before "play" (see start_segment)
  std::uint64_t set_start_bytes_ = 0;  // (as set; start_bytes_ is more on a device that stalled)
  bool step_up_on_ = true;             // (start_step_up)
  std::uint64_t start_bytes_ = 0;      // and, with a picture, how many bytes of the stream
  std::uint64_t filler_after_ms_ = 0;  // a start's filler: sent once this much sound and picture went
  // How often the held start was looked at (release_start_hold), and the longest wait between.
  struct HoldLooks {
    std::optional<std::chrono::steady_clock::time_point> last;
    std::chrono::steady_clock::duration longest_gap{};
    std::uint32_t count = 0;
  };
  HoldLooks hold_looks_;
  std::shared_ptr<const Event> update_wake_ =
      std::make_shared<const Event>(Event::Reset::Manual);  // (get_trigger_event)
  bool wake_on_demand_ = true;                              // (update_wake_)
  bool buffering_with_picture_ = true;                      // (PcmStream picture_bounds_buffering)
  bool filler_on_ = true;                                   // (start_filler)
  bool flac_in_use_ = false;

  PcmFormat format_;
  // Oldest first; the last one is the stream being written.
  std::deque<Segment> segments_;
  // A different track was announced; the next write starts its stream.
  bool boundary_pending_ = false;
  std::uint64_t noted_half_seconds_ = 0;  // (the start's notes: see write())
  bool picture_sent_ = false;             // the stream being written carries a picture

  bool paused_ = false;
  settings::PictureFormat picture_format_;  // the running pipeline's (see Advanced)
  settings::SoundFormat sound_in_use_;      // as the newest stream began, and as followed since
  std::uint32_t bridge_ms_ = 0;             // the restart bridge being run (follow_bridge); 0: none
  std::uint64_t changes_seen_ = 0;          // cast_settings_changed's count when last looked at
  std::uint64_t frames_total_ = 0;          // sample frames written, all streams
  std::uint64_t track_from_frame_ = 0;  // frames_total_ where the playing track began (from a seek's place)
  bool picture_on_demand_ = false;      // and whether its frames are made on demand
  bool skipped_ = false;                // a flush happened: the next stream replaces what was playing
  // Set while a fresh stream is held paused on the device (see release_start_hold).
  std::optional<std::chrono::steady_clock::time_point> start_hold_;
  // Digital volume (stays 1.0 when the device's own volume is being controlled).
  double gain_ = 1.0;

  // The track most recently announced by foobar2000 and what to show for it.
  metadb_handle_ptr track_;
  std::string title_;
  std::string artist_;
  std::string album_;
  double track_seconds_ = 0.0;
  bool renewal_asked_ = false;  // (renew_before_the_limit: once a stream)
  std::string shed_note_;       // why the sound's blocks are as they are, if not plain (sound_shed)
  // The live figures (sound_now: the once-a-second report's): of which stream, how many of its
  // closed seconds were taken, and the figures with their history.
  mutable const PcmStream* tally_stream_ = nullptr;
  mutable std::uint64_t seconds_taken_ = 0;
  mutable SoundNow sound_now_;
  std::shared_ptr<CoverArtRequest> cover_art_;
  // The last stream lost and given again (lost_stream_given_again): which, when, how many before it,
  // and whether the new one could not be made (set on the main thread).
  struct LostTry {
    std::uint64_t load_id = 0;
    std::chrono::steady_clock::time_point first_at;  // the first of those within the bound
    std::chrono::steady_clock::time_point at;
    std::size_t given = 0;  // new streams given since first_at
    std::shared_ptr<std::atomic<bool>> failed;
  };
  std::optional<LostTry> lost_try_;
  PcmStream::RoundTrips round_trips_;  // the last second's, as told with the status

  // The picture's format for `visualiser` on this device: as kept, with the visualizer's own
  // choices (the Visualizers page: its encoder speed and size) and the device's level and ceiling.
  [[nodiscard]] settings::PictureFormat format_for(const GUID& visualiser) const {
    settings::PictureFormat format = settings::picture_format();
    visualizers::apply_to(visualiser, format);
    format.level = cast::level_to_tell(format.hevc, device_model_, format.level);
    if (format.ceiling_kbps == 0) {  // (none set: the level's, bounded by the device's own)
      format.ceiling_kbps = cast::device_ceiling_kbps(format.hevc, device_model_, format.width, format.height,
                                                      format.frames_per_second, format.level);
    }
    // HEVC at 10 bits failed on this device: the same picture at 8 bits there (a format of its own,
    // so a try of its own; the failure noted is the last one, so 10 bits are tried again after an
    // 8-bit picture fails too).
    if (format.hevc && format.ten_bit &&
        video_settings::picture_failed_on(device_key_, picture_named(visualiser, format))) {
      format.ten_bit = false;
    }
    return format;
  }

  // The sound's settings changed (cast_settings_changed): a new stream where its format or its
  // blocks change, else the gain and the shed's level and tuning taken by the running streams from
  // their next block (settings_scope.h), or nothing where nothing in use changed. False when a new
  // stream was asked for.
  bool follow_sound() {
    const settings::SoundFormat sound = settings::sound_format();
    const settings::Scope scope = settings::sound_scope(sound_in_use_, sound);
    // Into or out of shedding: within the streams only where they began with variable blocks.
    const bool turned = settings::sheds(sound_in_use_) != settings::sheds(sound);
    const bool fixed_blocks = std::ranges::any_of(
        segments_, [](const Segment& segment) { return !segment.stream->shed().variable_blocks; });
    if ((scope == settings::Scope::Stream || (turned && fixed_blocks)) && !segments_.empty()) {
      fb2k::inMainThread([] { restart_stream_in_place(); });
      return false;
    }
    if (scope == settings::Scope::Retune) {
      apply_volume();
      in_use_.attenuation_db = sound.attenuation_db;
      if (settings::sheds(sound) || turned) {
        const sound::ShedTuning tuning{
            .top_hz = sound.shed_top_hz, .shaped = sound.shed_shaped, .follows = sound.shed_follows};
        const auto level = static_cast<std::uint8_t>(settings::sheds(sound) ? sound.shed_deepest : 0);
        for (const Segment& segment : segments_) {
          segment.stream->retune_shed(level, tuning);
        }
      }
      log(LogLevel::Info, "output: the sound's settings taken in place, the stream going on");
    }
    sound_in_use_ = sound;
    return true;
  }

  // The picture's settings changed (cast_settings_changed): what it runs compared with what
  // is kept, and the least that works done (settings_scope.h) - how the visualizer draws retuned,
  // another visualizer swapped in, the layout made again in place - the stream going on. A new
  // stream instead (asked of foobar2000's main thread) when the change needs one (the encoder's
  // settings, the stream's size, rate, codec or route) or anything else forbids the lighter way:
  // frames on demand turned, the picture failed or resting, a visualizer that may not be sent.
  void follow_settings() {
    const std::uint64_t asked = g_changes.load();
    if (asked == changes_seen_) {
      return;
    }
    changes_seen_ = asked;
    if (!follow_sound()) {
      return;  // (a new stream: the picture's settings go with it)
    }
    if (picture_ == nullptr || !picture_sent_) {
      return;  // no picture running: the next stream takes what is kept
    }
    const GUID visualiser = visualizers::in_use();
    const settings::PictureFormat format = format_for(visualiser);
    const settings::Scope scope = settings::picture_scope(picture_format_, format);
    const bool other = visualiser != picture_visualiser_;
    if (scope == settings::Scope::None && !other) {
      return;
    }
    const bool sendable =
        !other || (visualiser != pfc::guid_null && !visualizers::disabled(visualiser) &&
                   !video_settings::picture_failed_on(device_key_, picture_named(visualiser, format)));
    if (scope >= settings::Scope::Encoder || !sendable ||
        settings::picture_on_demand() != picture_on_demand_ || picture_->failed() || picture_->resting()) {
      fb2k::inMainThread([] { restart_stream_in_place(); });
      return;
    }
    if (scope == settings::Scope::Composer) {
      picture_->recompose(format);
    }
    if (other) {
      picture_->switch_visualiser(visualiser, format);  // (its drawing settings with it)
    } else if (scope != settings::Scope::None) {
      picture_->retune(format);
    }
    picture_visualiser_ = visualiser;
    picture_format_ = format;
    note_picture_decision(other ? "sent: another visualizer in the same picture, the stream going on"
                                : "sent: the picture's settings taken in place, the stream going on");
  }

  // When on_update() first saw that the device had been told about the current stream.
  std::optional<std::chrono::steady_clock::time_point> load_announced_;
};

}  // namespace

bool chromecast_output_selected() {
  outputCoreConfig_t config{};
  output_manager_v2::get()->getCoreConfig(config);
  return config.m_output == kOutputGuid;
}

void cast_settings_changed() {
  g_changes.fetch_add(1);
}

std::string_view restart_stream_in_place() {
  if (!chromecast_output_selected()) {
    return "foobar2000 does not play through it";
  }
  const playback_control::ptr playback = playback_control::get();
  if (!playback->is_playing()) {
    return "nothing is playing";
  }
  if (!playback->playback_can_seek()) {
    return "this track cannot seek";
  }
  // A twentieth of a second back: a seek to the very place it plays foobar2000 does not take -
  // seen with the device stuck buffering, where that place stands still (in playback it has
  // moved on a little by the time the seek is asked). Before that much has played - a stream
  // lost while its start is held, where the place reads 0 - a twentieth forward instead.
  constexpr double kStepSeconds = 0.05;
  const double now = playback->playback_get_position();
  const double to = now >= kStepSeconds ? now - kStepSeconds : now + kStepSeconds;
  log(LogLevel::Debug, "Stream: a new one from {:.3f} s (playing at {:.3f} s)", to, now);
  playback->playback_seek(to);
  return {};
}

namespace {

class OutputEntry : public output_entry_v4 {
 public:
  void instantiate(service_ptr_t<output>& out, const GUID& device, double buffer_length, bool dither,
                   t_uint32 bit_depth) override {
    out = fb2k::service_new<OutputChromecast>(device, buffer_length, dither, bit_depth);
  }

  void enum_devices(output_device_enum_callback& callback) override {
    DeviceDirectory& directory = DeviceDirectory::instance();
    directory.refresh_manual_devices();
    for (const DeviceInfo& device : directory.registry().devices()) {
      callback.on_device(guid_from_device_id(device.id), device.name.c_str(),
                         static_cast<unsigned>(device.name.size()));
    }
  }

  GUID get_guid() override { return kOutputGuid; }
  const char* get_name() override { return "Chromecast"; }

  t_uint32 get_config_flags() override {
    return static_cast<t_uint32>(flag_needs_bitdepth_config) |
           static_cast<t_uint32>(flag_needs_device_list_prefixes) | static_cast<t_uint32>(flag_high_latency);
  }

  // ---- output_entry_v2
  // With "Volume slider sets device volume" on, foobar2000 gets a control for the
  // device's own volume and stops applying a gain of its own.
  bool get_volume_control(const GUID& device, volume_control::ptr& out) override {
    const bool enabled = settings::control_device_volume();
    // Logged because when foobar2000 asks is not documented, and it decides whether
    // its volume UI shows the device's volume at all.
    log(LogLevel::Info, "foobar2000 asked for a device volume control: {}",
        enabled ? "provided" : "declined");
    if (!enabled) {
      return false;
    }
    out = make_volume_control(device_id_from_guid(device));
    return true;
  }
  bool hasVisualisation() override { return true; }

  // ---- output_entry_v3
  void add_notify(output_devices_notify* notify) override { DeviceDirectory::instance().add_notify(notify); }
  void remove_notify(output_devices_notify* notify) override {
    DeviceDirectory::instance().remove_notify(notify);
  }
  // Remembered devices stay listed whether or not they are online, so there is
  // nothing extra to pin.
  void set_pinned_device(const GUID& /*device*/) override {}

  // ---- output_entry_v4
  size_t device_property(const GUID& /*device*/, const GUID& property, size_t /*arg1*/, void* /*arg2*/,
                         size_t /*arg2_size*/) override {
    if (property == output_props::default_bit_depth) {
      return kDefaultBitDepth;
    }
    if (property == output_props::max_bit_depth) {
      return kMaxBitDepth;
    }
    // Not foobar2000's to offer: the stream is 24 bits (16-bit sound costs no more in
    // it), or 16 by our own setting for a device that cannot play 24.
    if (property == output_props::user_bit_depth) {
      return 0;
    }
    return 0;
  }
};

service_factory_single_t<OutputEntry> g_output_entry;

}  // namespace
}  // namespace foc
