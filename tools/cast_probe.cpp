// cast_probe - exercises the core against real devices, without foobar2000.
//
//   cast_probe discover [seconds]            list Cast devices on the network (passive)
//   cast_probe connect <host> [port]         connect and start the receiver application
//   cast_probe tone <host> [port] [seconds]  play a quiet 440 Hz test tone
//   cast_probe meta <host> [port] [seconds]  same tone; a third of the way in, ask the device to
//                                            change the on-screen title in place
//
// `connect` and `tone` change what the device is doing (a TV may switch input or
// power on); `discover` only listens.
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <iostream>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "core/cast_session.h"
#include "core/discovery.h"
#include "core/log.h"
#include "core/pcm_stream.h"
#include "core/stream_server.h"
#include "core/trace.h"

namespace {

using namespace std::chrono_literals;

constexpr std::uint16_t kDefaultPort = 8009;
constexpr int kDefaultDiscoverSeconds = 5;
constexpr int kDefaultToneSeconds = 5;
constexpr int kDefaultMetaSeconds = 25;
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
              << "  id=" << device.id.to_hex() << '\n';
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

// Tops the stream up with a quiet sine tone, finishing it once `total_frames` have
// been written. Returns the new count of frames generated.
std::uint64_t feed_tone(foc::PcmStream& stream, std::uint64_t generated, std::uint64_t total_frames) {
  constexpr double kFrequency = 440.0;
  constexpr float kAmplitude = 0.01F;  // -40 dBFS: audible, not intrusive
  constexpr std::size_t kBlockFrames = 4410;
  const foc::PcmFormat& format = stream.format();
  std::vector<float> block;
  while (generated < total_frames && stream.writable_frames() >= kBlockFrames) {
    block.clear();
    for (std::size_t frame = 0; frame < kBlockFrames; ++frame) {
      const double phase = 2.0 * std::numbers::pi * kFrequency * static_cast<double>(generated + frame) /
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

int tone(const foc::CastEndpoint& endpoint, int seconds, bool update_metadata) {
  constexpr foc::PcmFormat kFormat{.sample_rate = 44100, .channels = 2, .bits_per_sample = 16};
  foc::StreamServer server(0);
  if (!server.ok()) {
    std::cout << "error: " << server.error() << '\n';
    return 1;
  }
  constexpr std::size_t kLeadSeconds = 3;
  const auto stream = std::make_shared<foc::PcmStream>(
      kFormat, foc::PcmStream::Options{.capacity_frames = kFormat.sample_rate,
                                       .lead_frames = std::size_t{kFormat.sample_rate} * kLeadSeconds});
  const std::string path = server.publish(stream);

  foc::CastSession session(endpoint);
  if (!wait_ready(session)) {
    return 1;
  }
  session.load(foc::LoadRequest{.load_id = 1,
                                .http_port = server.port(),
                                .path = path,
                                .content_type = std::string(foc::PcmStream::content_type()),
                                .title = update_metadata ? "ONE - before the update" : "cast_probe test tone",
                                .artist = update_metadata ? "first artist" : "",
                                .album = update_metadata ? "first album" : "",
                                .image_path = {}});

  const std::uint64_t total_frames =
      static_cast<std::uint64_t>(kFormat.sample_rate) * static_cast<std::uint64_t>(seconds);
  std::uint64_t generated = 0;
  foc::PlayerState last_state = foc::PlayerState::Unknown;
  // A third of the way in, so even a short run shows a clear before and after.
  const std::chrono::seconds update_after{std::max(seconds / 3, 2)};
  std::optional<std::chrono::steady_clock::time_point> playing_since;
  bool update_sent = !update_metadata;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds) + kReadyTimeout;
  while (std::chrono::steady_clock::now() < deadline) {
    generated = feed_tone(*stream, generated, total_frames);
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

int usage() {
  std::cout << "usage:\n"
               "  cast_probe discover [seconds]\n"
               "  cast_probe connect <host> [port]\n"
               "  cast_probe tone <host> [port] [seconds]\n"
               "  cast_probe meta <host> [port] [seconds]\n";
  return 2;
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
  if (command == "discover") {
    return discover(arguments.size() > 1 ? parse_or(arguments[1], kDefaultDiscoverSeconds)
                                         : kDefaultDiscoverSeconds);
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
  if (command == "tone" || command == "meta") {
    const bool update_metadata = command == "meta";
    const int fallback = update_metadata ? kDefaultMetaSeconds : kDefaultToneSeconds;
    return tone(endpoint, arguments.size() > 3 ? parse_or(arguments[3], fallback) : fallback,
                update_metadata);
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
