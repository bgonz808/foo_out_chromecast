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
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>

#include "core/cast_session.h"
#include "core/log.h"
#include "core/pcm_stream.h"
#include "core/stream_server.h"
#include "core/sync.h"
#include "core/trace.h"
#include "cover_art.h"
#include "device_directory.h"
#include "settings.h"

namespace foc {
namespace {

using namespace std::chrono_literals;

constexpr GUID kOutputGuid = {0x76f9d752, 0x6c4e, 0x4fdd, {0x99, 0x3b, 0x65, 0x61, 0x8d, 0xe2, 0x09, 0x4c}};

// How long instantiation waits for a remembered-but-not-yet-seen device.
constexpr auto kDeviceWait = 3s;
// How long a load request is held back for the cover-art lookup to finish.
constexpr auto kCoverArtWait = 400ms;
// How long the device gets to connect back for the audio after being told to load it.
// It normally does so within a second; silence this long means it cannot reach us.
constexpr auto kFetchTimeout = 10s;
constexpr double kMinBufferSeconds = 0.25;
constexpr double kMaxBufferSeconds = 10.0;
constexpr unsigned kDefaultBitDepth = 16;
constexpr unsigned kMaxBitDepth = 24;
constexpr unsigned kMaxChannels = 2;
// foobar2000 treats this and anything below as silence.
constexpr double kMuteDecibels = -100.0;
constexpr double kDecibelBase = 10.0;
constexpr double kDecibelsPerDecade = 20.0;
// Device volume is a perceptual 0..1 scale, not a gain. Spreading foobar2000's dB
// range with a square-root law keeps the usable part of the slider usable.
constexpr double kDeviceVolumeDecibelsPerDecade = 40.0;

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

class OutputChromecast : public output_impl {
 public:
  OutputChromecast(const GUID& device, double buffer_length, bool /*dither*/, t_uint32 bit_depth)
      : buffer_seconds_(std::clamp(buffer_length, kMinBufferSeconds, kMaxBufferSeconds)),
        bits_per_sample_(bit_depth > kDefaultBitDepth ? kMaxBitDepth : kDefaultBitDepth),
        device_volume_(settings::control_device_volume()),
        per_track_(settings::stream_per_track()) {
    DeviceDirectory& directory = DeviceDirectory::instance();
    directory.refresh_manual_devices();
    const std::optional<DeviceInfo> info =
        directory.registry().find_online(device_id_from_guid(device), kDeviceWait);
    if (!info) {
      throw exception_output_device_not_found();
    }
    device_name_ = info->name;
    server_ = acquire_stream_server();
    session_ =
        std::make_unique<CastSession>(CastEndpoint{.host = info->host, .port = info->port},
                                      CastSession::Options{.stop_app_on_close = settings::stop_app_on_close(),
                                                           .app_id = settings::receiver_app_id()});
    // Read here rather than only at startup, so the checkbox works without a restart.
    set_log_level(settings::debug_logging() ? LogLevel::Debug : LogLevel::Info);
    log(LogLevel::Info, "connecting to \"{}\" at {}:{}", device_name_, info->host, info->port);
    log(LogLevel::Info, "settings: {}, lead {} ms, send interval {} ms, {} volume, protocol log {}",
        per_track_ ? "one stream per track" : "continuous gapless stream", settings::lead_ms(),
        settings::send_interval_ms(), device_volume_ ? "device" : "digital",
        settings::debug_logging() ? "on" : "off");
  }

  ~OutputChromecast() { drop_streams(); }

  OutputChromecast(const OutputChromecast&) = delete;
  OutputChromecast& operator=(const OutputChromecast&) = delete;
  OutputChromecast(OutputChromecast&&) = delete;
  OutputChromecast& operator=(OutputChromecast&&) = delete;

  // ---- output

  void pause(bool state) override {
    paused_ = state;
    session_->set_paused(state);
    for (const Segment& segment : segments_) {
      segment.stream->set_paused(state);
    }
  }

  void volume_set(double decibels) override {
    if (device_volume_) {
      const double level =
          decibels <= kMuteDecibels ? 0.0 : std::pow(kDecibelBase, decibels / kDeviceVolumeDecibelsPerDecade);
      session_->set_volume(level);
    } else {
      // Applied while the samples are converted in write(), in the same pass; the
      // device's own volume is left alone. 0 dB is exactly 1.0, i.e. no change.
      gain_ = decibels <= kMuteDecibels
                  ? 0.0
                  : std::pow(kDecibelBase, std::min(decibels, 0.0) / kDecibelsPerDecade);
    }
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
    // foobar2000 may announce the same track more than once; only a different
    // track is a boundary, and only then is the cover looked up again.
    const bool changed = track_ != track;
    if (per_track_ && changed && track_.is_valid() && !segments_.empty()) {
      boundary_pending_ = true;
    }
    track_ = track;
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

 protected:
  // ---- output_impl

  void on_update() override {
    send_pending(false);
    const SessionSnapshot snapshot = session_->snapshot();
    if (snapshot.phase == SessionPhase::Failed) {
      if (snapshot.failure == SessionFailure::Interrupted) {
        throw exception_output_interrupted();
      }
      throw pfc::exception(("Chromecast \"" + device_name_ + "\": " + snapshot.error).c_str());
    }
    const MediaSnapshot& media = snapshot.media;
    retire_played_segments(media.load_id);
    const Segment* current = find_segment(media.load_id);
    if (current == nullptr) {
      return;  // the device has not been told about any of our streams yet
    }
    adapt_pacing(*current->stream, media);
    check_stream_was_fetched(*current->stream);
    if (media.load_failed || media.idle_reason == IdleReason::Error) {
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
    if (segments_.empty() || boundary_pending_) {
      return capacity_frames();
    }
    return segments_.back().stream->writable_frames();
  }

  void write(const audio_chunk& chunk) override {
    if (segments_.empty()) {
      trace::first_audio();
      start_segment(RequestKind::Load);
    } else if (std::exchange(boundary_pending_, false)) {
      // A new track begins with these samples: close the previous track's stream and
      // queue a new one. The device finishes the old one, then moves on by itself,
      // taking the new title, artwork and duration with it.
      send_pending(true);
      segments_.back().stream->finish();
      start_segment(RequestKind::Enqueue);
    }
    send_pending(false);
    const std::span<const audio_sample> samples(chunk.get_data(), chunk.get_used_size());
    segments_.back().stream->write(samples, gain_);
  }

  t_size get_latency_samples() override { return get_latency_samples_v2().soft; }

  // Latency = what foobar2000 has handed over minus what the device has played,
  // summed over every stream the device has not finished yet.
  latencySamples_t get_latency_samples_v2() override {
    if (segments_.empty()) {
      return {.soft = 0, .hard = 0};
    }
    const MediaSnapshot media = session_->snapshot().media;
    const Segment* current = find_segment(media.load_id);
    std::uint64_t queued = 0;
    bool reached_current = current == nullptr;  // none playing yet: everything is queued
    for (const Segment& segment : segments_) {
      if (&segment == current) {
        reached_current = true;
        queued += unplayed_frames(segment, media);
      } else if (reached_current) {
        queued += segment.stream->frames_written();  // waiting behind the playing stream
      }
      // Streams before the playing one have been played out completely.
    }
    const auto total = static_cast<std::size_t>(queued);
    const bool progressing = current != nullptr && media.player_state == PlayerState::Playing;
    return {.soft = total, .hard = progressing ? total : 0};
  }

  void on_flush() override {
    trace::flush();
    drop_streams();
  }

  void on_force_play() override {
    // A very short stream may end before the cover lookup does; do not hold it up.
    send_pending(true);
    if (!segments_.empty()) {
      // End of the stream: the device plays out its buffer, then reports FINISHED.
      segments_.back().stream->finish();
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
    Load,    // replace whatever the device is playing
    Enqueue  // play after the stream before it
  };

  // A request to the device that is held back briefly for the cover-art lookup.
  struct PendingRequest {
    LoadRequest request;
    RequestKind kind = RequestKind::Load;
    std::chrono::steady_clock::time_point deadline;
  };

  [[nodiscard]] std::size_t capacity_frames() const {
    return static_cast<std::size_t>(buffer_seconds_ * format_.sample_rate);
  }

  [[nodiscard]] const Segment* find_segment(std::uint64_t load_id) const {
    const auto found = std::ranges::find_if(
        segments_, [load_id](const Segment& segment) { return segment.load_id == load_id; });
    return found != segments_.end() ? &*found : nullptr;
  }

  // Frames of the stream the device is on that it has not played yet.
  [[nodiscard]] std::uint64_t unplayed_frames(const Segment& segment, const MediaSnapshot& media) const {
    const std::uint64_t written = segment.stream->frames_written();
    if (!media.acknowledged) {
      return written;
    }
    if (media.player_state == PlayerState::Idle && media.idle_reason == IdleReason::Finished) {
      return 0;
    }
    const double seconds = std::max(0.0, media.position_at(std::chrono::steady_clock::now()));
    // The device cannot have played more than it has been sent.
    const std::uint64_t played =
        std::min(static_cast<std::uint64_t>(seconds * format_.sample_rate), segment.stream->frames_read());
    return written - std::min(written, played);
  }

  // Pace the stream only while the device is actually playing it (or deliberately
  // paused). Whenever the device is trying to play but is not - starting up, or
  // re-buffering after a stumble - it gets everything that is ready: measured on a
  // real device, a stumble under real-time pacing lasted 10 s, without it 0 s.
  void adapt_pacing(PcmStream& stream, const MediaSnapshot& media) const {
    const bool settled =
        paused_ || media.player_state == PlayerState::Playing || media.player_state == PlayerState::Paused;
    if (stream.set_pacing(settled)) {
      trace::pacing(settled);
    }
  }

  // Opens a new HTTP stream and prepares the request that tells the device about it.
  void start_segment(RequestKind kind) {
    constexpr std::uint64_t kMillisecondsPerSecond = 1000;
    const std::uint64_t lead_frames =
        (std::uint64_t{settings::lead_ms()} * format_.sample_rate) / kMillisecondsPerSecond;
    Segment segment;
    segment.stream = std::make_shared<PcmStream>(
        format_,
        PcmStream::Options{.capacity_frames = capacity_frames(),
                           .lead_frames = static_cast<std::size_t>(lead_frames),
                           .send_interval = std::chrono::milliseconds(settings::send_interval_ms())});
    segment.stream->set_paused(paused_);
    segment.path = server_->publish(segment.stream);
    if (segment.path.empty()) {
      throw pfc::exception("Chromecast: cannot publish the audio stream");
    }
    segment.load_id = next_load_id();
    pending_ = PendingRequest{
        .request = LoadRequest{.load_id = segment.load_id,
                               .http_port = server_->port(),
                               .path = segment.path,
                               .content_type = std::string(PcmStream::content_type()),
                               .title = title_.empty() ? std::string("foobar2000") : title_,
                               .artist = artist_,
                               .album = album_,
                               .image_path = {},
                               // Only a stream that starts exactly at a track boundary is known
                               // to run for the track's whole length.
                               .duration_seconds = kind == RequestKind::Enqueue ? track_seconds_ : 0.0},
        .kind = kind,
        .deadline = std::chrono::steady_clock::now() + kCoverArtWait};
    segments_.push_back(std::move(segment));
  }

  // Sends the held-back request for the newest stream. It waits briefly while the
  // cover-art lookup is still running, so the picture can go out with it (the device
  // only takes metadata when a stream is loaded or queued). Audio keeps filling the
  // ring meanwhile.
  void send_pending(bool force) {
    if (!pending_ || segments_.empty()) {
      return;
    }
    const bool art_ready = !cover_art_ || cover_art_->done();
    if (!force && !art_ready && std::chrono::steady_clock::now() < pending_->deadline) {
      return;
    }
    if (cover_art_) {
      pending_->request.image_path = cover_art_->path();
    }
    // The device fetches the picture some time after this request; the stream keeps
    // the lookup (and with it the published image) alive until it is retired.
    segments_.back().cover_art = cover_art_;
    if (pending_->kind == RequestKind::Enqueue) {
      session_->enqueue(std::move(pending_->request));
    } else {
      session_->load(std::move(pending_->request));
    }
    pending_.reset();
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
      server_->withdraw(segments_.front().path);
      segments_.pop_front();
    }
  }

  // Called once the device has been told to load `stream`. A Cast device pulls its
  // audio from this computer; if it never connects, playback would sit there
  // forever with nothing to explain why. The usual cause is Windows Firewall:
  // foobar2000 is typically allowed on Private networks only, so a home network
  // that Windows has classified as Public silently drops the device's request.
  void check_stream_was_fetched(const PcmStream& stream) {
    if (paused_ || stream.has_had_reader()) {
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
  void drop_streams() {
    pending_.reset();
    boundary_pending_ = false;
    load_announced_.reset();
    if (segments_.empty()) {
      return;
    }
    for (const Segment& segment : segments_) {
      segment.stream->abort();
      server_->withdraw(segment.path);
    }
    segments_.clear();
    session_->unload();
  }

  const double buffer_seconds_;
  const unsigned bits_per_sample_;
  const bool device_volume_;
  // true: a new stream per track, so the device's screen follows the track.
  // false: one continuous stream, gapless, with the screen fixed at its first track.
  const bool per_track_;
  std::string device_name_;

  std::shared_ptr<StreamServer> server_;
  std::unique_ptr<CastSession> session_;

  PcmFormat format_;
  // Oldest first; the last one is the stream being written.
  std::deque<Segment> segments_;
  std::optional<PendingRequest> pending_;
  // A different track was announced; the next write starts its stream.
  bool boundary_pending_ = false;

  bool paused_ = false;
  // Digital volume (stays 1.0 when the device's own volume is being controlled).
  double gain_ = 1.0;

  // The track most recently announced by foobar2000 and what to show for it.
  metadb_handle_ptr track_;
  std::string title_;
  std::string artist_;
  std::string album_;
  double track_seconds_ = 0.0;
  std::shared_ptr<CoverArtRequest> cover_art_;

  // When on_update() first saw that the device had been told about the current stream.
  std::optional<std::chrono::steady_clock::time_point> load_announced_;
};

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
  bool get_volume_control(const GUID& /*device*/, volume_control::ptr& /*out*/) override { return false; }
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
    if (property == output_props::user_bit_depth) {
      return 1;
    }
    return 0;
  }
};

service_factory_single_t<OutputEntry> g_output_entry;

}  // namespace
}  // namespace foc
