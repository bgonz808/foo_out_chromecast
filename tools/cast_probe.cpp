// cast_probe - exercises the core against real devices, without foobar2000.
//
//   cast_probe discover [seconds]            list Cast devices on the network (passive)
//   cast_probe connect <host> [port]         connect and start the receiver application
//   cast_probe tone <host> [port] [seconds]  play a quiet 440 Hz test tone
//   cast_probe queue <host> [port] [seconds] two tones as two queue items; times the hand-over
//   cast_probe art <host> [port] [delay]     withholds the artwork: does audio wait for it?
//   cast_probe fields <host> [port] [secs]   every metadata field labelled with its own name
//   cast_probe level <host> [port] [0-1]     the device's volume; with a value, set it
//   cast_probe volume <host> [port]          requests low volume levels; prints what the device reports
//   cast_probe soak <host> <port> <bits> <seconds> [router]  a long tone with pings to the device
//                                            and the router alongside, to place a delay
//   cast_probe format <host> <port> <bits> [rate] [x]  plays the tone in that format (x: extensible WAV
//   header) cast_probe meta <host> [port] [seconds]  same tone; a third of the way in, ask the device to
//                                            change the on-screen title in place
//
//   cast_probe video <host> <port> [width height fps profile b-frames seconds kbps hw]
//                                            plays a generated H.264 clip: does the device take it?
//   cast_probe encoders                      the video encoders Windows offers, and the one to use
//   cast_probe videofile <out.mp4> [width height fps profile b-frames seconds kbps hw]
//                                            only writes that clip, for inspection
//
// `connect` and `tone` change what the device is doing (a TV may switch input or
// power on); `discover` only listens.
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iostream>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "av_test.h"
#include "core/cast_session.h"
#include "core/discovery.h"
#include "core/log.h"
#include "core/pcm_stream.h"
#include "core/stream_server.h"
#include "core/trace.h"
#include "core/video/encode/encoder_catalog.h"
#include "core/video/encode/nv12.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/stream/video_frames.h"
#include "test_video.h"

// The Windows networking headers pulled in by core/net.h must come first.
#include <iphlpapi.h>
// IcmpAPI.h relies on the declarations above: keep it after them.
#include <IcmpAPI.h>

namespace {

using namespace std::chrono_literals;

constexpr std::uint16_t kDefaultPort = 8009;
constexpr int kDefaultDiscoverSeconds = 5;
constexpr int kDefaultToneSeconds = 5;
constexpr foc::PcmFormat kCdFormat{.sample_rate = 44100, .channels = 2, .bits_per_sample = 16};
constexpr int kDefaultMetaSeconds = 25;
constexpr int kDefaultQueueSeconds = 8;
constexpr int kDefaultArtDelay = 4;
constexpr int kDefaultFieldsSeconds = 20;
constexpr double kToneFrequency = 440.0;
constexpr double kHighToneFrequency = 660.0;
constexpr auto kReadyTimeout = 30s;
constexpr auto kPollInterval = 100ms;

template <typename Int>
Int parse_or(std::string_view text, Int fallback) {
  Int value{};
  const char* const first = text.data();
  const char* const last = first + text.size();  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  const auto [end, error] = std::from_chars(first, last, value);
  return error == std::errc{} && end == last ? value : fallback;
}

std::string_view phase_name(foc::SessionPhase phase) {
  switch (phase) {
    case foc::SessionPhase::Connecting:
      return "connecting";
    case foc::SessionPhase::Launching:
      return "launching";
    case foc::SessionPhase::Ready:
      return "ready";
    case foc::SessionPhase::Reconnecting:
      return "reconnecting";
    case foc::SessionPhase::Failed:
      return "failed";
  }
  return "?";
}

std::string_view player_state_name(foc::PlayerState state) {
  switch (state) {
    case foc::PlayerState::Unknown:
      return "unknown";
    case foc::PlayerState::Idle:
      return "idle";
    case foc::PlayerState::Buffering:
      return "buffering";
    case foc::PlayerState::Playing:
      return "playing";
    case foc::PlayerState::Paused:
      return "paused";
  }
  return "?";
}

int discover(int seconds) {
  foc::DeviceRegistry registry;
  registry.start();
  std::cout << "Browsing for Cast devices for " << seconds << " s...\n";
  std::this_thread::sleep_for(std::chrono::seconds(seconds));
  const std::vector<foc::DeviceInfo> devices = registry.devices();
  registry.stop();
  for (const foc::DeviceInfo& device : devices) {
    std::cout << "  " << device.name << "  [" << device.model << "]  " << device.host << ':' << device.port
              << "  id=" << device.id.to_hex()
              << "  ca=" << (device.capabilities ? std::to_string(*device.capabilities) : std::string("-"))
              << (foc::shows_pictures(device) ? "  (screen)" : "  (no screen)") << '\n';
  }
  std::cout << devices.size() << " device(s) found\n";
  return devices.empty() ? 1 : 0;
}

// Waits until the session is ready (true) or has failed / timed out (false).
bool wait_ready(const foc::CastSession& session) {
  const auto deadline = std::chrono::steady_clock::now() + kReadyTimeout;
  foc::SessionPhase last = foc::SessionPhase::Failed;
  while (std::chrono::steady_clock::now() < deadline) {
    const foc::SessionSnapshot snapshot = session.snapshot();
    if (snapshot.phase != last) {
      last = snapshot.phase;
      std::cout << "session: " << phase_name(last) << '\n';
    }
    if (snapshot.phase == foc::SessionPhase::Ready) {
      if (snapshot.volume_level) {
        std::cout << "device volume: " << *snapshot.volume_level << '\n';
      }
      return true;
    }
    if (snapshot.phase == foc::SessionPhase::Failed) {
      std::cout << "error: " << snapshot.error << '\n';
      return false;
    }
    std::this_thread::sleep_for(kPollInterval);
  }
  std::cout << "error: timed out\n";
  return false;
}

int connect(const foc::CastEndpoint& endpoint) {
  const foc::CastSession session(endpoint);
  return wait_ready(session) ? 0 : 1;
}

// The device's volume level (0-1) as "level: <value>"; with `wanted`, set to that first and
// printed as "level: <before> -> <after>" - for a test to pin the device quiet and put it
// back as it was.
int level(const foc::CastEndpoint& endpoint, std::span<const std::string_view> arguments) {
  constexpr auto kSettle = 1500ms;
  constexpr std::size_t kLevelArgument = 3;
  std::optional<double> wanted;
  if (arguments.size() > kLevelArgument) {
    const std::string_view text = arguments[kLevelArgument];
    double value = 0.0;
    if (std::from_chars(std::to_address(text.begin()), std::to_address(text.end()), value).ec ==
        std::errc{}) {
      wanted = value;
    }
  }
  foc::CastSession session(endpoint);
  if (!wait_ready(session)) {
    return 1;
  }
  const double before = session.snapshot().volume_level.value_or(-1.0);
  if (!wanted) {
    std::cout << "level: " << before << '\n';
    return 0;
  }
  session.set_volume(std::clamp(*wanted, 0.0, 1.0));
  std::this_thread::sleep_for(kSettle);
  std::cout << "level: " << before << " -> " << session.snapshot().volume_level.value_or(-1.0) << '\n';
  return 0;
}

// Tops the stream up with a quiet sine tone, finishing it once `total_frames` have
// been written. Returns the new count of frames generated.
std::uint64_t feed_tone(foc::PcmStream& stream, std::uint64_t generated, std::uint64_t total_frames,
                        double frequency) {
  constexpr float kAmplitude = 0.01F;  // -40 dBFS: audible, not intrusive
  constexpr std::size_t kBlockFrames = 4410;
  const foc::PcmFormat& format = stream.format();
  std::vector<float> block;
  while (generated < total_frames && stream.writable_frames() >= kBlockFrames) {
    block.clear();
    for (std::size_t frame = 0; frame < kBlockFrames; ++frame) {
      const double phase = 2.0 * std::numbers::pi * frequency * static_cast<double>(generated + frame) /
                           static_cast<double>(format.sample_rate);
      const float sample = kAmplitude * static_cast<float>(std::sin(phase));
      block.insert(block.end(), format.channels, sample);
    }
    generated += stream.write(block);
    if (generated >= total_frames) {
      stream.finish();
    }
  }
  return generated;
}

// How the test stream is packaged.
enum class HeaderForm : std::uint8_t { Plain, Extensible, Flac };

int tone(const foc::CastEndpoint& endpoint, int seconds, bool update_metadata, const foc::PcmFormat& format,
         HeaderForm extensible_header = HeaderForm::Plain) {
  foc::StreamServer server(0);
  if (!server.ok()) {
    std::cout << "error: " << server.error() << '\n';
    return 1;
  }
  constexpr std::size_t kLeadSeconds = 3;
  const auto stream = std::make_shared<foc::PcmStream>(
      format, foc::PcmStream::Options{.capacity_frames = format.sample_rate,
                                      .lead_frames = std::size_t{format.sample_rate} * kLeadSeconds,
                                      .send_interval = foc::kDefaultSendInterval,
                                      .extensible_header = extensible_header == HeaderForm::Extensible,
                                      .flac = extensible_header == HeaderForm::Flac});
  const std::string path = server.publish(stream);

  foc::CastSession session(endpoint);
  if (!wait_ready(session)) {
    return 1;
  }
  foc::LoadRequest request;
  request.load_id = 1;
  request.http_port = server.port();
  request.path = path;
  request.content_type = std::string(stream->content_type());
  request.title = update_metadata ? "ONE - before the update" : "cast_probe test tone";
  if (update_metadata) {
    request.artist = "first artist";
    request.album = "first album";
  }
  session.load(std::move(request));

  const std::uint64_t total_frames =
      static_cast<std::uint64_t>(format.sample_rate) * static_cast<std::uint64_t>(seconds);
  std::uint64_t generated = 0;
  foc::PlayerState last_state = foc::PlayerState::Unknown;
  // A third of the way in, so even a short run shows a clear before and after.
  const std::chrono::seconds update_after{std::max(seconds / 3, 2)};
  std::optional<std::chrono::steady_clock::time_point> playing_since;
  bool update_sent = !update_metadata;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds) + kReadyTimeout;
  while (std::chrono::steady_clock::now() < deadline) {
    generated = feed_tone(*stream, generated, total_frames, kToneFrequency);
    const foc::SessionSnapshot snapshot = session.snapshot();
    if (snapshot.phase == foc::SessionPhase::Failed) {
      std::cout << "error: " << snapshot.error << '\n';
      return 1;
    }
    if (snapshot.media.load_failed) {
      std::cout << "error: the device rejected the stream\n";
      return 1;
    }
    if (snapshot.media.player_state == foc::PlayerState::Playing && !playing_since) {
      playing_since = std::chrono::steady_clock::now();
    }
    if (!update_sent && playing_since && std::chrono::steady_clock::now() - *playing_since >= update_after) {
      update_sent = true;
      std::cout << "==== sending in-place metadata update now: watch the screen ====\n";
      session.update_metadata(foc::DisplayMetadata{.title = "TWO - after the update",
                                                   .artist = "second artist",
                                                   .album = "second album",
                                                   .image_path = {}});
    }
    if (snapshot.media.player_state != last_state) {
      last_state = snapshot.media.player_state;
      std::cout << "player: " << player_state_name(last_state) << " at "
                << snapshot.media.position_at(std::chrono::steady_clock::now()) << " s, sent "
                << stream->frames_read() << " frames\n";
    }
    if (snapshot.media.idle_reason == foc::IdleReason::Finished) {
      std::cout << "finished\n";
      return 0;
    }
    std::this_thread::sleep_for(kPollInterval);
  }
  std::cout << "error: playback did not finish in time\n";
  return 1;
}

// One of the two streams of the queue test.
struct QueueTrack {
  std::shared_ptr<foc::PcmStream> stream;
  std::string path;
  double frequency = 0.0;
  std::uint64_t generated = 0;
};

// Wall-clock moments of the queue test, each recorded the first time it is seen.
struct QueueTimeline {
  using Moment = std::optional<std::chrono::steady_clock::time_point>;
  Moment first_playing;   // device started playing the first item
  Moment second_fetched;  // device connected to fetch the second item
  Moment first_drained;   // everything of the first item has been sent
  Moment switched;        // device reports the second item as current
  Moment second_playing;  // device reports the second item playing
  Moment finished;        // device finished the queue

  static void mark(Moment& moment, bool condition) {
    if (!moment && condition) {
      moment = std::chrono::steady_clock::now();
    }
  }
};

double seconds_between(const QueueTimeline::Moment& from, const QueueTimeline::Moment& to) {
  return from && to ? std::chrono::duration<double>(*to - *from).count() : -1.0;
}

void print_queue_timeline(const QueueTimeline& timeline, int seconds) {
  const auto since_start = [&timeline](const QueueTimeline::Moment& moment) {
    return seconds_between(timeline.first_playing, moment);
  };
  std::cout << "timeline, seconds after the first item started playing (-1 = never seen):\n"
            << "  device fetched the second item:      " << since_start(timeline.second_fetched) << '\n'
            << "  first item fully sent:               " << since_start(timeline.first_drained) << '\n'
            << "  device reports second item current:  " << since_start(timeline.switched) << '\n'
            << "  device reports second item playing:  " << since_start(timeline.second_playing) << '\n'
            << "  device finished the queue:           " << since_start(timeline.finished) << '\n';
  if (timeline.first_playing && timeline.finished) {
    const double total = since_start(timeline.finished);
    const double audio = 2.0 * static_cast<double>(seconds);
    std::cout << "audio queued: " << audio << " s; device took " << total << " s\n"
              << "==== time not spent playing (hand-over gap plus start/end overhead): " << (total - audio)
              << " s ====\n";
  }
}

// Plays two tones of different pitch as two queue items and times how the device
// gets from one to the other.
int queue_test(const foc::CastEndpoint& endpoint, int seconds, bool declare_duration) {
  constexpr foc::PcmFormat kFormat{.sample_rate = 44100, .channels = 2, .bits_per_sample = 16};
  constexpr std::size_t kLeadSeconds = 3;
  constexpr auto kQueuePoll = 20ms;

  foc::StreamServer server(0);
  if (!server.ok()) {
    std::cout << "error: " << server.error() << '\n';
    return 1;
  }
  const foc::PcmStream::Options options{.capacity_frames = kFormat.sample_rate,
                                        .lead_frames = std::size_t{kFormat.sample_rate} * kLeadSeconds};
  const auto low_stream = std::make_shared<foc::PcmStream>(kFormat, options);
  const auto high_stream = std::make_shared<foc::PcmStream>(kFormat, options);
  QueueTrack first{
      .stream = low_stream, .path = server.publish(low_stream), .frequency = kToneFrequency, .generated = 0};
  QueueTrack second{.stream = high_stream,
                    .path = server.publish(high_stream),
                    .frequency = kHighToneFrequency,
                    .generated = 0};
  const std::uint64_t total_frames =
      static_cast<std::uint64_t>(kFormat.sample_rate) * static_cast<std::uint64_t>(seconds);
  const auto request_for = [&server, seconds, declare_duration](const QueueTrack& track, std::uint64_t id,
                                                                const char* title) {
    foc::LoadRequest request;
    request.load_id = id;
    request.http_port = server.port();
    request.path = track.path;
    request.content_type = std::string("audio/wav");
    request.title = title;
    request.artist = "queue test";
    request.duration_seconds = declare_duration ? static_cast<double>(seconds) : 0.0;
    return request;
  };

  foc::CastSession session(endpoint);
  if (!wait_ready(session)) {
    return 1;
  }
  session.load(request_for(first, 1, "ONE - first queue item (low tone)"));

  QueueTimeline timeline;
  bool queued = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2 * seconds) + kReadyTimeout;
  while (std::chrono::steady_clock::now() < deadline && !timeline.finished) {
    first.generated = feed_tone(*first.stream, first.generated, total_frames, first.frequency);
    second.generated = feed_tone(*second.stream, second.generated, total_frames, second.frequency);

    const foc::SessionSnapshot snapshot = session.snapshot();
    if (snapshot.phase == foc::SessionPhase::Failed || snapshot.media.load_failed) {
      std::cout << "error: " << (snapshot.error.empty() ? "the device rejected the stream" : snapshot.error)
                << '\n';
      return 1;
    }
    const foc::MediaSnapshot& media = snapshot.media;
    const bool playing = media.player_state == foc::PlayerState::Playing;
    if (!queued && media.load_id == 1 && media.acknowledged) {
      queued = true;
      session.enqueue(request_for(second, 2, "TWO - second queue item (high tone)"));
      std::cout << "queued the second item\n";
    }
    QueueTimeline::mark(timeline.first_playing, media.load_id == 1 && playing);
    QueueTimeline::mark(timeline.second_fetched, second.stream->has_had_reader());
    QueueTimeline::mark(timeline.first_drained, first.stream->frames_read() >= total_frames);
    QueueTimeline::mark(timeline.switched, media.load_id == 2);
    QueueTimeline::mark(timeline.second_playing, media.load_id == 2 && playing);
    QueueTimeline::mark(timeline.finished,
                        media.load_id == 2 && media.idle_reason == foc::IdleReason::Finished);
    std::this_thread::sleep_for(kQueuePoll);
  }
  print_queue_timeline(timeline, seconds);
  return timeline.finished ? 0 : 1;
}

// A solid orange 24-bit BMP, built in memory: enough to see whether, and when,
// artwork appears on the device.
std::shared_ptr<foc::StreamServer::Resource> make_test_image() {
  constexpr std::uint32_t kSide = 256;
  constexpr std::uint32_t kHeaderBytes = 54;
  constexpr std::uint32_t kInfoHeaderBytes = 40;
  constexpr std::uint32_t kPixelsPerMetre = 2835;  // 72 dpi
  constexpr std::uint32_t kPixelBytes = kSide * kSide * 3;
  constexpr std::array<std::uint8_t, 3> kOrangeBgr{0x10, 0x90, 0xF0};
  auto image = std::make_shared<foc::StreamServer::Resource>();
  image->content_type = "image/bmp";
  image->extension = ".bmp";
  std::vector<std::byte> out;
  const auto put = [&out](std::uint32_t value, unsigned bytes) {
    for (unsigned index = 0; index < bytes; ++index) {
      out.push_back(static_cast<std::byte>((value >> (index * 8U)) & 0xFFU));
    }
  };
  put('B', 1);
  put('M', 1);
  put(kHeaderBytes + kPixelBytes, 4);  // file size
  put(0, 4);                           // reserved
  put(kHeaderBytes, 4);                // offset of the pixel data
  put(kInfoHeaderBytes, 4);            // BITMAPINFOHEADER size
  put(kSide, 4);
  put(kSide, 4);
  put(1, 2);   // planes
  put(24, 2);  // bits per pixel
  put(0, 4);   // uncompressed
  put(kPixelBytes, 4);
  put(kPixelsPerMetre, 4);  // horizontal resolution
  put(kPixelsPerMetre, 4);  // vertical resolution
  put(0, 4);                // palette colours
  put(0, 4);                // important colours
  for (std::uint32_t pixel = 0; pixel < kSide * kSide; ++pixel) {
    for (const std::uint8_t channel : kOrangeBgr) {
      out.push_back(static_cast<std::byte>(channel));
    }
  }
  image->hold(std::move(out));
  return image;
}

// What a display test sends and when its artwork becomes available.
struct DisplayTest {
  foc::LoadRequest request;   // metadata to show; stream fields are filled in
  int seconds = 0;            // length of the tone
  int art_delay_seconds = 0;  // how long the device is kept waiting for the picture
};

// Plays a tone with the given metadata and supplies the artwork after a delay,
// reporting when the device started playing relative to both.
int display_test(const foc::CastEndpoint& endpoint, DisplayTest test) {
  constexpr foc::PcmFormat kFormat{.sample_rate = 44100, .channels = 2, .bits_per_sample = 16};
  constexpr std::size_t kLeadSeconds = 3;
  foc::StreamServer server(0);
  if (!server.ok()) {
    std::cout << "error: " << server.error() << '\n';
    return 1;
  }
  const auto stream = std::make_shared<foc::PcmStream>(
      kFormat, foc::PcmStream::Options{.capacity_frames = kFormat.sample_rate,
                                       .lead_frames = std::size_t{kFormat.sample_rate} * kLeadSeconds});
  const std::string art_path = server.reserve_resource();
  test.request.load_id = 1;
  test.request.http_port = server.port();
  test.request.path = server.publish(stream);
  test.request.content_type = std::string("audio/wav");
  test.request.image_path = art_path;

  foc::CastSession session(endpoint);
  if (!wait_ready(session)) {
    return 1;
  }
  const auto loaded = std::chrono::steady_clock::now();
  session.load(test.request);
  const auto since_load = [loaded] {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - loaded).count();
  };

  const std::uint64_t total_frames =
      static_cast<std::uint64_t>(kFormat.sample_rate) * static_cast<std::uint64_t>(test.seconds);
  std::uint64_t generated = 0;
  bool art_supplied = false;
  bool playing_reported = false;
  const auto deadline = loaded + std::chrono::seconds(test.seconds) + kReadyTimeout;
  while (std::chrono::steady_clock::now() < deadline) {
    generated = feed_tone(*stream, generated, total_frames, kToneFrequency);
    if (!art_supplied && since_load() >= static_cast<double>(test.art_delay_seconds)) {
      art_supplied = true;
      (void)server.resolve_resource(art_path, make_test_image());
      std::cout << "artwork supplied " << since_load() << " s after the load request\n";
    }
    const foc::SessionSnapshot snapshot = session.snapshot();
    if (snapshot.phase == foc::SessionPhase::Failed || snapshot.media.load_failed) {
      std::cout << "error: " << (snapshot.error.empty() ? "the device rejected the stream" : snapshot.error)
                << '\n';
      return 1;
    }
    if (!playing_reported && snapshot.media.player_state == foc::PlayerState::Playing) {
      playing_reported = true;
      std::cout << "device playing " << since_load() << " s after the load request (artwork "
                << (art_supplied ? "already supplied" : "still pending") << ")\n";
    }
    if (snapshot.media.idle_reason == foc::IdleReason::Finished) {
      std::cout << "finished\n";
      return 0;
    }
    std::this_thread::sleep_for(kPollInterval);
  }
  std::cout << "error: playback did not finish in time\n";
  return 1;
}

// Does a slow picture hold up the audio? The artwork is withheld for a few seconds.
int art_test(const foc::CastEndpoint& endpoint, int delay_seconds) {
  constexpr int kToneAfterArt = 8;
  DisplayTest test;
  test.request.title = "Artwork arrives " + std::to_string(delay_seconds) + " s late";
  test.request.artist = "audio should already be playing";
  test.seconds = delay_seconds + kToneAfterArt;
  test.art_delay_seconds = delay_seconds;
  return display_test(endpoint, std::move(test));
}

// Which fields does the receiver draw, and where? Every field carries its own name.
int fields_test(const foc::CastEndpoint& endpoint, int seconds) {
  DisplayTest test;
  test.request.title = "TITLE field";
  test.request.artist = "ARTIST field";
  test.request.album = "ALBUM NAME field";
  test.request.album_artist = "ALBUM ARTIST field";
  test.request.composer = "COMPOSER field";
  test.request.release_date = "1999-12-31";
  test.request.track_number = 7;
  test.request.disc_number = 2;
  test.request.duration_seconds = static_cast<double>(seconds);
  test.seconds = seconds;
  return display_test(endpoint, std::move(test));
}

// Asks for a few low volume levels and prints what the device reports back, then
// restores the level it started at. Shows how the device rounds a request.
int volume_test(const foc::CastEndpoint& endpoint) {
  constexpr std::array<double, 6> kRequests{0.0001, 0.0004, 0.0025, 0.01, 0.02, 0.05};
  constexpr auto kSettle = 1500ms;
  foc::CastSession session(endpoint);
  if (!wait_ready(session)) {
    return 1;
  }
  const double original = session.snapshot().volume_level.value_or(0.0);
  std::cout << "starting level: " << original << '\n';
  for (const double request : kRequests) {
    session.set_volume(request);
    std::this_thread::sleep_for(kSettle);
    std::cout << "requested " << request << " -> device reports "
              << session.snapshot().volume_level.value_or(-1.0) << '\n';
  }
  session.set_volume(original);
  std::this_thread::sleep_for(kSettle);
  std::cout << "restored to " << session.snapshot().volume_level.value_or(-1.0) << '\n';
  return 0;
}

// Times the float -> PCM conversion: the plugin's only per-sample work.
int bench() {
  constexpr std::size_t kChunk = 2048;  // samples per call, like foobar2000's chunks
  constexpr std::size_t kCalls = 200000;
  constexpr double kStep = 0.01;
  constexpr double kAmplitude = 0.7;
  constexpr double kNanosPerSecond = 1e9;
  std::vector<double> input(kChunk);
  for (std::size_t index = 0; index < kChunk; ++index) {
    input[index] = kAmplitude * std::sin(static_cast<double>(index) * kStep);
  }
  std::vector<std::byte> out;
  for (const unsigned bits : {16U, 24U}) {
    std::uint64_t checksum = 0;
    const auto begin = std::chrono::steady_clock::now();
    for (std::size_t call = 0; call < kCalls; ++call) {
      out.clear();
      foc::convert_float_to_pcm(std::span<const double>(input), bits, out, 1.0);
      checksum += static_cast<std::uint64_t>(out[call % out.size()]);
    }
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - begin;
    std::cout << bits
              << "-bit: " << (elapsed.count() * kNanosPerSecond) / static_cast<double>(kChunk * kCalls)
              << " ns per sample (checksum " << checksum << ")\n";
  }
  return 0;
}

// Pings one address a few times a second on its own thread and remembers every
// round trip. Diagnostic only: run next to a stream, it shows whether a delay is
// on the way to the router (the wireless hop from this machine), beyond it, or
// neither (the device itself).
class Pinger {
 public:
  Pinger(std::string label, std::string address) : label_(std::move(label)), address_(std::move(address)) {
    thread_ = std::thread([this] { run(); });
  }
  ~Pinger() {
    stop_.store(true);
    if (thread_.joinable()) {
      thread_.join();
    }
  }
  Pinger(const Pinger&) = delete;
  Pinger& operator=(const Pinger&) = delete;
  Pinger(Pinger&&) = delete;
  Pinger& operator=(Pinger&&) = delete;

  // Call after the destructor's join is not possible; so: stop, then report.
  void report() {
    stop_.store(true);
    if (thread_.joinable()) {
      thread_.join();
    }
    std::vector<std::uint32_t> sorted = times_;
    std::ranges::sort(sorted);
    const auto at = [&sorted](std::size_t numerator, std::size_t denominator) {
      return sorted.empty() ? 0U
                            : sorted[std::min(sorted.size() - 1, (sorted.size() * numerator) / denominator)];
    };
    constexpr std::size_t kPercent = 100;
    constexpr std::size_t kP99 = 99;
    std::cout << "ping " << label_ << " (" << address_ << "): " << times_.size() << " replies, " << lost_
              << " lost; ms median " << at(1, 2) << ", p99 " << at(kP99, kPercent) << ", max "
              << (sorted.empty() ? 0U : sorted.back()) << '\n';
  }

 private:
  void run() {
    constexpr auto kInterval = 200ms;  // five a second: a half-second delay shows in two or three
    constexpr DWORD kTimeoutMs = 2000;
    constexpr std::uint32_t kNotableMs = 100;
    constexpr std::size_t kPayloadBytes = 32;
    constexpr std::size_t kReplyBytes = sizeof(ICMP_ECHO_REPLY) + kPayloadBytes + 8;
    IPAddr target = 0;  // an IPv4 address in network order, which is what inet_pton writes
    HANDLE icmp = IcmpCreateFile();
    if (inet_pton(AF_INET, address_.c_str(), &target) != 1 || icmp == INVALID_HANDLE_VALUE) {
      std::cout << "ping " << label_ << ": cannot start" << '\n';
      return;
    }
    std::array<char, kPayloadBytes> payload{};
    std::array<std::byte, kReplyBytes> reply{};
    const auto began = std::chrono::steady_clock::now();
    while (!stop_.load()) {
      const auto sent = std::chrono::steady_clock::now();
      const DWORD replies = IcmpSendEcho(icmp, target, payload.data(), static_cast<WORD>(payload.size()),
                                         nullptr, reply.data(), static_cast<DWORD>(reply.size()), kTimeoutMs);
      const auto elapsed =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - sent);
      const double at_seconds = std::chrono::duration<double>(sent - began).count();
      if (replies == 0) {
        ++lost_;
        std::cout << "ping " << label_ << ": no reply at " << at_seconds << " s" << '\n';
      } else {
        const auto ms = static_cast<std::uint32_t>(elapsed.count());
        times_.push_back(ms);
        if (ms >= kNotableMs) {
          std::cout << "ping " << label_ << ": " << ms << " ms at " << at_seconds << " s" << '\n';
        }
      }
      std::this_thread::sleep_until(sent + kInterval);
    }
    IcmpCloseHandle(icmp);
  }

  const std::string label_;
  const std::string address_;
  std::atomic<bool> stop_{false};
  std::vector<std::uint32_t> times_;
  std::uint32_t lost_ = 0;
  std::thread thread_;
};

// cast_probe soak <host> <port> <bits> <seconds> <router>: a long tone, with pings to
// the device and to the router running alongside.
int soak(const foc::CastEndpoint& endpoint, std::span<const std::string_view> arguments) {
  constexpr std::uint16_t kDefaultBits = 16;
  constexpr int kDefaultSoakSeconds = 300;
  constexpr std::size_t kBitsArgument = 3;
  constexpr std::size_t kSecondsArgument = 4;
  constexpr std::size_t kRouterArgument = 5;
  const foc::PcmFormat format{.sample_rate = kCdFormat.sample_rate,
                              .channels = 2,
                              .bits_per_sample = arguments.size() > kBitsArgument
                                                     ? parse_or(arguments[kBitsArgument], kDefaultBits)
                                                     : kDefaultBits};
  const int seconds = arguments.size() > kSecondsArgument
                          ? parse_or(arguments[kSecondsArgument], kDefaultSoakSeconds)
                          : kDefaultSoakSeconds;
  Pinger device("device", endpoint.host);
  // Never leaves this machine: if this one is slow too, the machine stalled, not the network.
  Pinger loopback("this PC", "127.0.0.1");
  std::optional<Pinger> router;
  if (arguments.size() > kRouterArgument) {
    router.emplace("router", std::string(arguments[kRouterArgument]));
  }
  // Zero bits: pings only, to watch the network while something else is playing.
  int result = 0;
  if (format.bits_per_sample == 0) {
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
  } else {
    result = tone(endpoint, seconds, false, format);
  }
  device.report();
  loopback.report();
  if (router) {
    router->report();
  }
  return result;
}

std::string_view container_name(HeaderForm form) {
  switch (form) {
    case HeaderForm::Flac:
      return "FLAC";
    case HeaderForm::Extensible:
      return "WAV, extensible header";
    case HeaderForm::Plain:
      break;
  }
  return "WAV";
}

// cast_probe format <host> <port> <bits> [rate]: does the device play this format?
int format_test(const foc::CastEndpoint& endpoint, std::span<const std::string_view> arguments) {
  constexpr std::uint16_t kDefaultBits = 24;
  constexpr std::size_t kBitsArgument = 3;
  constexpr std::size_t kRateArgument = 4;
  const foc::PcmFormat format{.sample_rate = arguments.size() > kRateArgument
                                                 ? parse_or(arguments[kRateArgument], kCdFormat.sample_rate)
                                                 : kCdFormat.sample_rate,
                              .channels = 2,
                              .bits_per_sample = arguments.size() > kBitsArgument
                                                     ? parse_or(arguments[kBitsArgument], kDefaultBits)
                                                     : kDefaultBits};
  std::cout << "format: " << format.sample_rate << " Hz, " << format.bits_per_sample << "-bit" << '\n';
  constexpr std::size_t kHeaderArgument = 5;
  HeaderForm form = HeaderForm::Plain;
  if (arguments.size() > kHeaderArgument && arguments[kHeaderArgument] == "x") {
    form = HeaderForm::Extensible;
  } else if (arguments.size() > kHeaderArgument && arguments[kHeaderArgument] == "f") {
    form = HeaderForm::Flac;
  }
  std::cout << "container: " << container_name(form) << '\n';
  constexpr std::size_t kSecondsArgument = 6;
  const int seconds = arguments.size() > kSecondsArgument
                          ? parse_or(arguments[kSecondsArgument], kDefaultToneSeconds)
                          : kDefaultToneSeconds;
  return tone(endpoint, seconds, false, format, form);
}

// The clip's description from the command line: width height fps profile b-frames
// seconds kbps hw, each optional, starting at `first`.
foc::tools::VideoSpec parse_video_spec(std::span<const std::string_view> arguments, std::size_t first) {
  foc::tools::VideoSpec spec;
  const auto number = [&arguments, first](std::size_t offset, std::uint32_t fallback) {
    return arguments.size() > first + offset ? parse_or(arguments[first + offset], fallback) : fallback;
  };
  constexpr std::size_t kProfile = 3;
  constexpr std::size_t kBFrames = 4;
  constexpr std::size_t kSeconds = 5;
  constexpr std::size_t kKbps = 6;
  constexpr std::size_t kHardware = 7;
  spec.width = number(0, spec.width);
  spec.height = number(1, spec.height);
  spec.fps = number(2, spec.fps);
  if (arguments.size() > first + kProfile) {
    const std::string_view name = arguments[first + kProfile];
    if (name == "baseline") {
      spec.profile = foc::tools::H264Profile::Baseline;
    } else if (name == "main") {
      spec.profile = foc::tools::H264Profile::Main;
    }
  }
  spec.b_frames = number(kBFrames, spec.b_frames);
  spec.seconds = number(kSeconds, spec.seconds);
  spec.kbps = number(kKbps, spec.kbps);
  spec.hardware = arguments.size() > first + kHardware && arguments[first + kHardware] == "hw";
  return spec;
}

void print_video_spec(const foc::tools::VideoSpec& spec) {
  std::cout << "clip: " << spec.width << "x" << spec.height << " at " << spec.fps << " fps, H.264 "
            << foc::tools::profile_name(spec.profile) << ", " << spec.b_frames << " B-frames, "
            << spec.seconds << " s at " << spec.kbps << " kbit/s, "
            << (spec.hardware ? "hardware" : "software") << " encoder\n";
}

// A sync-test stream made with the plugin's own encoder and muxer: see av_test.h.
int av_file(std::span<const std::string_view> arguments) {
  if (arguments.size() < 2) {
    std::cout << "usage: cast_probe avfile <out.mp4> [seconds width height fps kbps]\n";
    return 2;
  }
  constexpr std::size_t kSeconds = 2;
  constexpr std::size_t kWidth = 3;
  constexpr std::size_t kHeight = 4;
  constexpr std::size_t kRate = 5;
  constexpr std::size_t kKbps = 6;
  foc::tools::AvTestSpec spec;
  const auto number = [&arguments](std::size_t index, std::uint32_t fallback) {
    return arguments.size() > index ? parse_or(arguments[index], fallback) : fallback;
  };
  spec.seconds = number(kSeconds, spec.seconds);
  spec.width = number(kWidth, spec.width);
  spec.height = number(kHeight, spec.height);
  spec.frames_per_second = number(kRate, spec.frames_per_second);
  spec.kbps = number(kKbps, spec.kbps);
  const std::string error = foc::tools::write_av_test(arguments[1], spec);
  if (!error.empty()) {
    std::cout << "error: " << error << '\n';
    return 1;
  }
  return 0;
}

int video_file(std::span<const std::string_view> arguments) {
  if (arguments.size() < 2) {
    std::cout
        << "usage: cast_probe videofile <out.mp4> [width height fps profile b-frames seconds kbps hw]\n";
    return 2;
  }
  const foc::tools::VideoSpec spec = parse_video_spec(arguments, 2);
  print_video_spec(spec);
  std::vector<std::byte> clip;
  const std::string error = foc::tools::make_test_video(spec, clip);
  if (!error.empty()) {
    std::cout << "error: " << error << '\n';
    return 1;
  }
  std::ofstream output(std::string(arguments[1]), std::ios::binary);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the clip's bytes as chars
  output.write(reinterpret_cast<const char*>(clip.data()), static_cast<std::streamsize>(clip.size()));
  std::cout << (output ? "written: " : "error: cannot write ") << clip.size() << " bytes\n";
  return output ? 0 : 1;
}

// Reads a whole file. False if it cannot be read or is empty.
bool read_whole_file(std::string_view name, std::vector<std::byte>& out) {
  std::ifstream input(std::string(name), std::ios::binary);
  input.seekg(0, std::ios::end);
  const std::streamoff size = input ? static_cast<std::streamoff>(input.tellg()) : 0;
  out.resize(static_cast<std::size_t>(std::max<std::streamoff>(size, 0)));
  input.seekg(0);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the file's bytes as chars
  input.read(reinterpret_cast<char*>(out.data()), size);
  return static_cast<bool>(input) && !out.empty();
}

// The clip to cast: an existing .mp4 file (its length in seconds may follow), or one
// made to order from the description. False, after saying why, if there is none.
bool prepare_clip(std::span<const std::string_view> arguments, foc::tools::VideoSpec& spec,
                  std::vector<std::byte>& clip) {
  constexpr std::uint32_t kFileSeconds = 6;
  if (!arguments.empty() && arguments.front().ends_with(".mp4")) {
    if (!read_whole_file(arguments.front(), clip)) {
      std::cout << "error: cannot read " << arguments.front() << '\n';
      return false;
    }
    spec.seconds = arguments.size() > 1 ? parse_or(arguments[1], kFileSeconds) : kFileSeconds;
    std::cout << "file: " << arguments.front() << ", " << spec.seconds << " s\n";
    return true;
  }
  spec = parse_video_spec(arguments, 0);
  print_video_spec(spec);
  if (const std::string error = foc::tools::make_test_video(spec, clip); !error.empty()) {
    std::cout << "error: " << error << '\n';
    return false;
  }
  return true;
}

// Does the device play this clip? Reports every change of state, how often it
// stopped to buffer after it had started, and how it ended.
int video_test(const foc::CastEndpoint& endpoint, std::span<const std::string_view> arguments) {
  constexpr std::size_t kFirstSpecArgument = 3;
  constexpr std::chrono::seconds kGrace{20};
  auto resource = std::make_shared<foc::StreamServer::Resource>();
  resource->content_type = "video/mp4";
  resource->extension = ".mp4";
  foc::tools::VideoSpec spec;
  std::vector<std::byte> clip;
  if (!prepare_clip(arguments.subspan(kFirstSpecArgument), spec, clip)) {
    return 1;
  }
  resource->hold(std::move(clip));
  std::cout << "clip size: " << resource->bytes().size() << " bytes\n";
  foc::StreamServer server(0);
  if (!server.ok()) {
    std::cout << "error: " << server.error() << '\n';
    return 1;
  }
  const std::string path = server.publish_resource(std::move(resource));
  foc::CastSession session(endpoint);
  if (!wait_ready(session)) {
    return 1;
  }
  foc::LoadRequest request;
  request.load_id = 1;
  request.http_port = server.port();
  request.path = path;
  request.content_type = "video/mp4";
  request.title = "cast_probe video test";
  request.duration_seconds = spec.seconds;
  session.load(std::move(request));

  foc::PlayerState last_state = foc::PlayerState::Unknown;
  bool played = false;
  int stalls = 0;
  double position = 0.0;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(spec.seconds) + kGrace;
  while (std::chrono::steady_clock::now() < deadline) {
    const foc::SessionSnapshot snapshot = session.snapshot();
    if (snapshot.phase == foc::SessionPhase::Failed) {
      std::cout << "RESULT: session failed: " << snapshot.error << '\n';
      return 1;
    }
    if (snapshot.media.load_failed || snapshot.media.idle_reason == foc::IdleReason::Error) {
      std::cout << "RESULT: rejected by the device" << (played ? " after it had started" : "") << '\n';
      return 1;
    }
    if (snapshot.media.player_state != last_state) {
      last_state = snapshot.media.player_state;
      position = snapshot.media.position_at(std::chrono::steady_clock::now());
      std::cout << "player: " << player_state_name(last_state) << " at " << position << " s\n";
      if (last_state == foc::PlayerState::Buffering && played) {
        ++stalls;
      }
      played = played || last_state == foc::PlayerState::Playing;
    }
    if (snapshot.media.idle_reason == foc::IdleReason::Finished) {
      std::cout << "RESULT: played to the end, " << stalls << " stops to buffer after starting\n";
      return 0;
    }
    std::this_thread::sleep_for(kPollInterval);
  }
  std::cout << "RESULT: did not finish in time (last state " << player_state_name(last_state) << " at "
            << position << " s, " << stalls << " stops to buffer)\n";
  return 1;
}

// The sync pattern (see av_test.h) made and sent as it goes, the way the plugin will
// cast: sound written into a live stream, pictures encoded as the sound's head
// advances, the server pairing the two as it sends. Says what the device did.
class AvLive {
 public:
  explicit AvLive(const foc::tools::AvTestSpec& spec)
      : spec_(spec),
        frames_(std::make_shared<foc::video::VideoFrames>(
            spec.width, spec.height, spec.frames_per_second,
            static_cast<std::size_t>(spec.frames_per_second) * kKeptSeconds)),
        picture_(static_cast<std::size_t>(spec.width) * spec.height),
        nv12_(foc::video::nv12_bytes(spec.width, spec.height)) {}

  [[nodiscard]] bool start() {
    foc::video::VideoEncoder::Setup setup;
    setup.width = spec_.width;
    setup.height = spec_.height;
    setup.frames_per_second = spec_.frames_per_second;
    setup.settings.kbps = spec_.kbps;
    setup.settings.effort = kMiddleEffort;
    setup.settings.keyframe_seconds = 2;
    if (!encoder_.start(setup)) {
      std::cout << "error: " << encoder_.problem() << '\n';
      return false;
    }
    std::cout << "encoder: " << encoder_.name() << (encoder_.hardware() ? " (hardware)" : " (software)")
              << '\n';
    return true;
  }

  [[nodiscard]] const std::shared_ptr<foc::video::VideoFrames>& frames() const noexcept FOC_LIFETIMEBOUND {
    return frames_;
  }

  // Writes what sound the stream has room for, then encodes pictures up to the
  // sound's head. False if the encoder failed.
  [[nodiscard]] bool produce(foc::PcmStream& stream) {
    constexpr std::size_t kBlockFrames = 4410;
    constexpr int kMostPicturesAtOnce = 6;  // so that the caller gets to look at the device in between
    const std::uint64_t total = static_cast<std::uint64_t>(spec_.seconds) * foc::tools::kAvTestSampleRate;
    while (sound_frames_ < total && stream.writable_frames() >= kBlockFrames) {
      block_.clear();
      for (std::size_t frame = 0; frame < kBlockFrames; ++frame) {
        const auto sample = static_cast<float>(foc::tools::av_test_sample(sound_frames_ + frame));
        block_.insert(block_.end(), 2, sample);
      }
      sound_frames_ += stream.write(block_);
      if (sound_frames_ >= total) {
        stream.finish();
      }
    }
    const std::uint64_t head = (sound_frames_ * spec_.frames_per_second) / foc::tools::kAvTestSampleRate;
    for (int made = 0; pictures_ < head && made < kMostPicturesAtOnce; ++made) {
      foc::tools::draw_av_test(picture_, spec_, static_cast<std::uint32_t>(pictures_));
      foc::video::bgra_to_nv12(picture_, spec_.width, spec_.height, nv12_);
      encoded_.clear();
      if (!encoder_.encode(nv12_, false, encoded_)) {
        std::cout << "error: " << encoder_.problem() << '\n';
        return false;
      }
      ++pictures_;
      for (foc::video::EncodedFrame& frame : encoded_) {
        frames_->push(std::move(frame));
      }
    }
    return true;
  }

  [[nodiscard]] std::uint64_t pictures() const noexcept { return pictures_; }

 private:
  static constexpr std::size_t kKeptSeconds = 8;
  static constexpr std::uint32_t kMiddleEffort = 50;

  foc::tools::AvTestSpec spec_;
  std::shared_ptr<foc::video::VideoFrames> frames_;
  foc::video::VideoEncoder encoder_;
  std::vector<std::uint32_t> picture_;
  std::vector<std::byte> nv12_;
  std::vector<foc::video::EncodedFrame> encoded_;
  std::vector<float> block_;
  std::uint64_t sound_frames_ = 0;
  std::uint64_t pictures_ = 0;
};

int av_live(const foc::CastEndpoint& endpoint, std::span<const std::string_view> arguments) {
  constexpr std::size_t kSeconds = 3;
  constexpr std::size_t kWidth = 4;
  constexpr std::size_t kHeight = 5;
  constexpr std::size_t kRate = 6;
  constexpr std::size_t kKbps = 7;
  constexpr std::uint32_t kDefaultSeconds = 30;
  constexpr std::size_t kLeadSeconds = 10;
  constexpr auto kProduceEvery = 2ms;
  constexpr std::chrono::seconds kGrace{30};
  foc::tools::AvTestSpec spec;
  const auto number = [&arguments](std::size_t index, std::uint32_t fallback) {
    return arguments.size() > index ? parse_or(arguments[index], fallback) : fallback;
  };
  spec.seconds = number(kSeconds, kDefaultSeconds);
  spec.width = number(kWidth, spec.width);
  spec.height = number(kHeight, spec.height);
  spec.frames_per_second = number(kRate, spec.frames_per_second);
  spec.kbps = number(kKbps, spec.kbps);
  AvLive live(spec);
  foc::StreamServer server(0);
  if (!server.ok() || !live.start()) {
    std::cout << "error: cannot start (" << server.error() << ")\n";
    return 1;
  }
  const foc::PcmFormat format{
      .sample_rate = foc::tools::kAvTestSampleRate, .channels = 2, .bits_per_sample = 16};
  const auto stream = std::make_shared<foc::PcmStream>(
      format,
      foc::PcmStream::Options{.capacity_frames = format.sample_rate,
                              .lead_frames = std::size_t{format.sample_rate} * kLeadSeconds,
                              .send_interval = foc::kDefaultSendInterval,
                              .extensible_header = false,
                              .flac = true},
      live.frames());
  const std::string path = server.publish(stream);
  foc::CastSession session(endpoint);
  if (!wait_ready(session)) {
    return 1;
  }
  foc::LoadRequest request;
  request.load_id = 1;
  request.http_port = server.port();
  request.path = path;
  request.content_type = std::string(stream->content_type());
  request.title = "cast_probe live picture and sound";
  session.load(std::move(request));

  foc::PlayerState last_state = foc::PlayerState::Unknown;
  int stalls = 0;
  bool played = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(spec.seconds) + kGrace;
  while (std::chrono::steady_clock::now() < deadline) {
    if (!live.produce(*stream)) {
      return 1;
    }
    const foc::SessionSnapshot snapshot = session.snapshot();
    if (snapshot.phase == foc::SessionPhase::Failed || snapshot.media.load_failed ||
        snapshot.media.idle_reason == foc::IdleReason::Error) {
      std::cout << "RESULT: the device gave up" << (played ? " after it had started" : "") << ": "
                << snapshot.error << '\n';
      return 1;
    }
    if (snapshot.media.player_state != last_state) {
      last_state = snapshot.media.player_state;
      std::cout << "player: " << player_state_name(last_state) << " at "
                << snapshot.media.position_at(std::chrono::steady_clock::now()) << " s; sound sent "
                << stream->frames_read() / format.sample_rate << " s, pictures made " << live.pictures()
                << '\n';
      stalls += (last_state == foc::PlayerState::Buffering && played) ? 1 : 0;
      played = played || last_state == foc::PlayerState::Playing;
    }
    if (snapshot.media.idle_reason == foc::IdleReason::Finished) {
      std::cout << "RESULT: played to the end, " << stalls << " stops to buffer after starting; "
                << live.frames()->dropped() << " pictures dropped unsent\n";
      return 0;
    }
    std::this_thread::sleep_for(kProduceEvery);
  }
  std::cout << "RESULT: did not finish in time (last state " << player_state_name(last_state) << ")\n";
  return 1;
}

void print_choice(std::span<const foc::video::EncoderInfo> encoders, bool device_plays_hevc) {
  const foc::video::EncoderInfo* chosen = foc::video::choose_encoder(encoders, device_plays_hevc);
  std::cout << (device_plays_hevc ? "for a device that plays HEVC: "
                                  : "for a device that plays only H.264: ");
  if (chosen == nullptr) {
    std::cout << "no usable encoder\n";
    return;
  }
  const foc::video::EncoderSettings settings = foc::video::default_settings(*chosen);
  std::cout << chosen->name << ", ";
  if (settings.rate_control == foc::video::RateControl::Quality) {
    std::cout << "quality " << settings.quality;
  } else {
    std::cout << "constant " << settings.kbps << " kbit/s";
  }
  std::cout << ", effort " << settings.effort << ", keyframe every " << settings.keyframe_seconds
            << " s, low-latency " << (settings.low_latency ? "on" : "off") << '\n';
}

int list_video_encoders() {
  const std::vector<foc::video::EncoderInfo> encoders = foc::video::list_encoders();
  for (const foc::video::EncoderInfo& encoder : encoders) {
    std::cout << foc::video::codec_name(encoder.codec) << ' ' << (encoder.hardware ? "hardware" : "software")
              << ": " << encoder.name << (encoder.vendor.empty() ? "" : " [" + encoder.vendor + "]")
              << (encoder.starts ? "" : "  (listed, but will not start)")
              << (encoder.takes_textures ? "  takes Direct3D 11 textures" : "") << '\n';
  }
  print_choice(encoders, true);
  print_choice(encoders, false);
  return encoders.empty() ? 1 : 0;
}

int usage() {
  std::cout << "usage:\n"
               "  cast_probe discover [seconds]\n"
               "  cast_probe connect <host> [port]\n"
               "  cast_probe tone <host> [port] [seconds]\n"
               "  cast_probe meta <host> [port] [seconds]\n"
               "  cast_probe queue <host> [port] [seconds-per-item]\n"
               "  cast_probe art <host> [port] [artwork-delay-seconds]\n"
               "  cast_probe fields <host> [port] [seconds]\n"
               "  cast_probe volume <host> [port]\n"
               "  cast_probe level <host> [port] [0-1]\n"
               "  cast_probe video <host> <port> [width height fps profile b-frames seconds kbps hw]\n"
               "  cast_probe video <host> <port> <file.mp4> [seconds]\n"
               "  cast_probe avlive <host> <port> [seconds width height fps kbps]\n"
               "  cast_probe avfile <out.mp4> [seconds width height fps kbps]\n"
               "  cast_probe videofile <out.mp4> [width height fps profile b-frames seconds kbps hw]\n"
               "  cast_probe encoders\n"
               "  cast_probe bench\n";
  return 2;
}

// The commands about the device's volume. Empty for any other command.
std::optional<int> run_volume_command(std::string_view command, const foc::CastEndpoint& endpoint,
                                      std::span<const std::string_view> arguments) {
  if (command == "volume") {
    return volume_test(endpoint);
  }
  if (command == "level") {
    return level(endpoint, arguments);
  }
  return std::nullopt;
}
// The commands that send a picture to a device. Empty for any other command.
std::optional<int> run_picture_command(std::string_view command, const foc::CastEndpoint& endpoint,
                                       std::span<const std::string_view> arguments) {
  if (command == "video") {
    return video_test(endpoint, arguments);
  }
  if (command == "avlive") {
    return av_live(endpoint, arguments);
  }
  return std::nullopt;
}

// The commands that need no device address. Empty for any other command.
std::optional<int> run_without_device(std::span<const std::string_view> arguments) {
  const std::string_view command = arguments.front();
  if (command == "bench") {
    return bench();
  }
  if (command == "videofile") {
    return video_file(arguments);
  }
  if (command == "avfile") {
    return av_file(arguments);
  }
  if (command == "encoders") {
    return list_video_encoders();
  }
  if (command == "discover") {
    return discover(arguments.size() > 1 ? parse_or(arguments[1], kDefaultDiscoverSeconds)
                                         : kDefaultDiscoverSeconds);
  }
  return std::nullopt;
}

int run(std::span<const std::string_view> arguments) {
  foc::trace::start();
  foc::set_log_level(foc::LogLevel::Debug);
  foc::set_log_sink(
      [](foc::LogLevel /*level*/, std::string_view message) { std::clog << "  [log] " << message << '\n'; });

  if (arguments.empty()) {
    return usage();
  }
  const std::string_view command = arguments.front();
  if (const std::optional<int> result = run_without_device(arguments); result) {
    return *result;
  }
  if (arguments.size() < 2) {
    return usage();
  }
  const foc::CastEndpoint endpoint{
      .host = std::string(arguments[1]),
      .port = arguments.size() > 2 ? parse_or(arguments[2], kDefaultPort) : kDefaultPort};
  if (command == "connect") {
    return connect(endpoint);
  }
  if (command == "soak") {
    return soak(endpoint, arguments);
  }
  if (const std::optional<int> result = run_picture_command(command, endpoint, arguments)) {
    return *result;
  }
  if (command == "format") {
    return format_test(endpoint, arguments);
  }
  if (command == "tone" || command == "meta") {
    const bool update_metadata = command == "meta";
    const int fallback = update_metadata ? kDefaultMetaSeconds : kDefaultToneSeconds;
    return tone(endpoint, arguments.size() > 3 ? parse_or(arguments[3], fallback) : fallback, update_metadata,
                kCdFormat);
  }
  if (const std::optional<int> result = run_volume_command(command, endpoint, arguments)) {
    return *result;
  }
  if (command == "art") {
    return art_test(endpoint,
                    arguments.size() > 3 ? parse_or(arguments[3], kDefaultArtDelay) : kDefaultArtDelay);
  }
  if (command == "fields") {
    return fields_test(endpoint, arguments.size() > 3 ? parse_or(arguments[3], kDefaultFieldsSeconds)
                                                      : kDefaultFieldsSeconds);
  }
  if (command == "queue") {
    // A fifth argument "noduration" withholds the stream length from the device.
    const bool declare_duration = arguments.size() <= 4 || arguments[4] != "noduration";
    const int seconds =
        arguments.size() > 3 ? parse_or(arguments[3], kDefaultQueueSeconds) : kDefaultQueueSeconds;
    return queue_test(endpoint, seconds, declare_duration);
  }
  return usage();
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const std::span<char*> raw(argv, static_cast<std::size_t>(argc));
    std::vector<std::string_view> arguments;
    for (const char* argument : raw.subspan(raw.empty() ? 0 : 1)) {
      arguments.emplace_back(argument);
    }
    const int result = run(arguments);
    foc::set_log_sink({});
    return result;
  } catch (const std::exception& error) {
    // C stdio here: iostream output can itself throw, and nothing may escape main().
    (void)std::fputs("fatal: ", stderr);
    (void)std::fputs(error.what(), stderr);
    (void)std::fputs("\n", stderr);
  } catch (...) {
    (void)std::fputs("fatal: unknown error\n", stderr);
  }
  return 3;
}
