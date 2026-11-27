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
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>

#include "core/cast_session.h"
#include "core/log.h"
#include "core/pcm_stream.h"
#include "core/stream_server.h"
#include "core/sync.h"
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
        device_volume_(settings::control_device_volume()) {
    DeviceDirectory& directory = DeviceDirectory::instance();
    directory.refresh_manual_devices();
    const std::optional<DeviceInfo> info =
        directory.registry().find_online(device_id_from_guid(device), kDeviceWait);
    if (!info) {
      throw exception_output_device_not_found();
    }
    device_name_ = info->name;
    server_ = acquire_stream_server();
    session_ = std::make_unique<CastSession>(
        CastEndpoint{.host = info->host, .port = info->port},
        CastSession::Options{.stop_app_on_close = settings::stop_app_on_close()});
    log(LogLevel::Info, "connecting to \"{}\" at {}:{}", device_name_, info->host, info->port);
  }

  ~OutputChromecast() { drop_stream(); }

  OutputChromecast(const OutputChromecast&) = delete;
  OutputChromecast& operator=(const OutputChromecast&) = delete;
  OutputChromecast(OutputChromecast&&) = delete;
  OutputChromecast& operator=(OutputChromecast&&) = delete;

  // ---- output

  void pause(bool state) override {
    paused_ = state;
    session_->set_paused(state);
    if (stream_) {
      stream_->set_paused(state);
    }
  }

  void volume_set(double decibels) override {
    if (device_volume_) {
      const double level =
          decibels <= kMuteDecibels ? 0.0 : std::pow(kDecibelBase, decibels / kDeviceVolumeDecibelsPerDecade);
      session_->set_volume(level);
    } else {
      // Applied to the samples in write(); the device's own volume is left alone.
      attenuate_ = decibels < 0.0;
      gain_ = decibels <= kMuteDecibels
                  ? audio_sample{0}
                  : static_cast<audio_sample>(std::pow(kDecibelBase, decibels / kDecibelsPerDecade));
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
    if (track &= source) {
      title_ = format_with(track, settings::title_format());
      artist_ = format_with(track, settings::artist_format());
      album_ = format_with(track, settings::album_format());
      // foobar2000 may announce the same track more than once; keep the lookup (and
      // the image it published) rather than starting over.
      if (!settings::show_cover_art()) {
        cover_art_.reset();
      } else if (!cover_art_ || cover_track_ != track) {
        cover_art_ = std::make_shared<CoverArtRequest>(track, server_);
      }
      cover_track_ = track;
    }
  }

 protected:
  // ---- output_impl

  void on_update() override {
    send_pending_load(false);
    const SessionSnapshot snapshot = session_->snapshot();
    if (snapshot.phase == SessionPhase::Failed) {
      if (snapshot.failure == SessionFailure::Interrupted) {
        throw exception_output_interrupted();
      }
      throw pfc::exception(("Chromecast \"" + device_name_ + "\": " + snapshot.error).c_str());
    }
    const MediaSnapshot& media = snapshot.media;
    if (!stream_ || media.load_id != load_id_) {
      return;
    }
    check_stream_was_fetched();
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
    drop_stream();
    format_ = PcmFormat{.sample_rate = spec.sampleRate,
                        .channels = static_cast<std::uint16_t>(spec.chanCount),
                        .bits_per_sample = static_cast<std::uint16_t>(bits_per_sample_)};
  }

  t_size can_write_samples() override { return stream_ ? stream_->writable_frames() : capacity_frames(); }

  void write(const audio_chunk& chunk) override {
    ensure_stream();
    send_pending_load(false);
    const std::span<const audio_sample> samples(chunk.get_data(), chunk.get_used_size());
    if (!attenuate_) {
      stream_->write(samples);
      return;
    }
    scaled_.assign(samples.begin(), samples.end());
    for (audio_sample& sample : scaled_) {
      sample *= gain_;
    }
    stream_->write(scaled_);
  }

  t_size get_latency_samples() override { return get_latency_samples_v2().soft; }

  // Latency = what foobar2000 has handed over minus what the device has played.
  latencySamples_t get_latency_samples_v2() override {
    if (!stream_) {
      return {.soft = 0, .hard = 0};
    }
    const std::uint64_t written = stream_->frames_written();
    const MediaSnapshot media = session_->snapshot().media;
    if (media.load_id != load_id_ || !media.acknowledged) {
      // The device has not started on this stream; everything is still queued.
      return {.soft = static_cast<std::size_t>(written), .hard = 0};
    }
    if (media.player_state == PlayerState::Idle && media.idle_reason == IdleReason::Finished) {
      return {.soft = 0, .hard = 0};
    }
    const double seconds = std::max(0.0, media.position_at(std::chrono::steady_clock::now()));
    // The device cannot have played more than it has been sent.
    const std::uint64_t played =
        std::min(static_cast<std::uint64_t>(seconds * format_.sample_rate), stream_->frames_read());
    const auto queued = static_cast<std::size_t>(written - std::min(written, played));
    return {.soft = queued, .hard = media.player_state == PlayerState::Playing ? queued : 0};
  }

  void on_flush() override { drop_stream(); }

  void on_force_play() override {
    // A very short stream may end before the cover lookup does; do not hold it up.
    send_pending_load(true);
    if (stream_) {
      // End of the stream: the device plays out its buffer, then reports FINISHED.
      stream_->finish();
    }
  }

 private:
  [[nodiscard]] std::size_t capacity_frames() const {
    return static_cast<std::size_t>(buffer_seconds_ * format_.sample_rate);
  }

  // Starts a new HTTP stream and tells the device to play it.
  void ensure_stream() {
    if (stream_) {
      return;
    }
    constexpr std::uint64_t kMillisecondsPerSecond = 1000;
    const std::uint64_t lead_frames =
        (std::uint64_t{settings::lead_ms()} * format_.sample_rate) / kMillisecondsPerSecond;
    stream_ = std::make_shared<PcmStream>(
        format_, PcmStream::Options{.capacity_frames = capacity_frames(),
                                    .lead_frames = static_cast<std::size_t>(lead_frames)});
    stream_->set_paused(paused_);
    stream_path_ = server_->publish(stream_);
    if (stream_path_.empty()) {
      throw pfc::exception("Chromecast: cannot publish the audio stream");
    }
    load_id_ = next_load_id();
    pending_load_ =
        PendingLoad{.request = LoadRequest{.load_id = load_id_,
                                           .http_port = server_->port(),
                                           .path = stream_path_,
                                           .content_type = std::string(PcmStream::content_type()),
                                           .title = title_.empty() ? std::string("foobar2000") : title_,
                                           .artist = artist_,
                                           .album = album_,
                                           .image_path = {}},
                    .deadline = std::chrono::steady_clock::now() + kCoverArtWait};
    send_pending_load(false);
  }

  // Tells the device to load the new stream. Held back briefly while the cover-art
  // lookup is still running, so the picture can go out with the request (the device
  // only takes metadata at load time). Audio keeps filling the ring meanwhile.
  void send_pending_load(bool force) {
    if (!pending_load_) {
      return;
    }
    const bool art_ready = !cover_art_ || cover_art_->done();
    if (!force && !art_ready && std::chrono::steady_clock::now() < pending_load_->deadline) {
      return;
    }
    if (cover_art_) {
      pending_load_->request.image_path = cover_art_->path();
    }
    // The device fetches the picture some time after this request. Hold on to it
    // until the next load, so a later track announcement cannot withdraw the image
    // while the device is still about to ask for it.
    loaded_cover_art_ = cover_art_;
    session_->load(std::move(pending_load_->request));
    pending_load_.reset();
  }

  // Called once the device has been told to load the current stream. A Cast device
  // pulls its audio from this computer; if it never connects, playback would sit
  // there forever with nothing to explain why. The usual cause is Windows Firewall:
  // foobar2000 is typically allowed on Private networks only, so a home network
  // that Windows has classified as Public silently drops the device's request.
  void check_stream_was_fetched() {
    if (paused_ || stream_->has_had_reader()) {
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

  // Ends the current stream immediately (seek, track change, format change, stop).
  void drop_stream() {
    if (!stream_) {
      return;
    }
    stream_->abort();
    server_->withdraw(stream_path_);
    stream_.reset();
    stream_path_.clear();
    load_id_ = 0;
    pending_load_.reset();
    load_announced_.reset();
    session_->unload();
  }

  const double buffer_seconds_;
  const unsigned bits_per_sample_;
  const bool device_volume_;
  std::string device_name_;

  std::shared_ptr<StreamServer> server_;
  std::unique_ptr<CastSession> session_;

  PcmFormat format_;
  std::shared_ptr<PcmStream> stream_;
  std::string stream_path_;
  std::uint64_t load_id_ = 0;

  bool paused_ = false;
  // Digital volume (used unless the device's own volume is being controlled).
  bool attenuate_ = false;
  audio_sample gain_ = 1;
  std::vector<audio_sample> scaled_;

  std::string title_;
  std::string artist_;
  std::string album_;
  // Cover of the most recently announced track, and the track it belongs to.
  std::shared_ptr<CoverArtRequest> cover_art_;
  metadb_handle_ptr cover_track_;
  // Cover that went out with the last load request; kept published until the next.
  std::shared_ptr<CoverArtRequest> loaded_cover_art_;

  struct PendingLoad {
    LoadRequest request;
    std::chrono::steady_clock::time_point deadline;
  };
  std::optional<PendingLoad> pending_load_;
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
