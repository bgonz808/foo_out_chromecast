// Event Tracing for Windows (ETW) events, so the component's activity can be lined
// up with CPU samples and network activity in Windows Performance Analyzer.
//
//   Provider name: foo_out_chromecast
//   Provider GUID: 8dc9c1ef-3e87-4413-abb3-718295454a3a
//
// Capture with, for example:
//   xperf -start foc -on 8dc9c1ef-3e87-4413-abb3-718295454a3a -f foc.etl
//   ...
//   xperf -stop foc
//
// The events are self-describing (TraceLogging): no manifest has to be installed.
// When nobody is listening an event costs one predictable branch.
#pragma once

#include <cstdint>
#include <string_view>

namespace foc::trace {

// Registers / unregisters the provider with the system. Safe to call repeatedly.
void start() noexcept;
void stop() noexcept;

// The control connection to `device` changed phase ("connecting", "ready", ...).
void session_phase(std::string_view device, std::string_view phase) noexcept;
// `device` was told to load the stream at `path`.
void load(std::string_view device, std::string_view path) noexcept;
// `device` reported its player state and position.
void media_status(std::string_view device, std::string_view state, double position_seconds) noexcept;

// foobar2000 discarded queued audio (seek, manual track change, stop).
void flush() noexcept;
// The first audio after a flush (or at the start of playback) reached the plugin.
void first_audio() noexcept;
// Pacing of the playing stream was restored (true) or suspended (false).
void pacing(bool enabled) noexcept;
// A load request was held back because an earlier one is still being processed.
void load_deferred(std::string_view device) noexcept;

// The lookup of a track's cover finished: its size as stored (0 if there is none
// a device can show) and how long foobar2000 took to produce it.
void art_loaded(std::uint32_t bytes, std::uint32_t load_ms) noexcept;
// A device fetched a cover: how long the request waited for the lookup, how long
// the transfer took, and whether all of it went out.
void art_served(std::uint32_t bytes, std::uint32_t wait_ms, std::uint32_t send_ms, bool complete) noexcept;

// The device was told to start playing a stream it had been loading paused: how
// long it was held, and how much audio had been sent to it by then.
void start_released(std::uint32_t held_ms, std::uint32_t sent_ms) noexcept;

// A device connected and started pulling an audio stream.
void stream_start(std::uint32_t sample_rate, std::uint32_t channels, std::uint32_t bits_per_sample) noexcept;
// Once a second per active stream: what went to the device since the last report.
void stream_stats(std::uint64_t bytes, std::uint32_t sends) noexcept;
// Every few seconds while playing: the values the current stream is really using,
// which can differ from the settings until playback is restarted.
struct StreamConfig {
  std::uint32_t sample_rate = 0;
  std::uint32_t bits_per_sample = 0;
  std::uint32_t buffer_ms = 0;         // foobar2000's buffer length, as given to the output
  std::uint32_t lead_ms = 0;           // device buffer lead
  std::uint32_t send_interval_ms = 0;  // after limiting
  std::uint32_t position_check_s = 0;
  std::uint32_t attenuation_db = 0;
  bool device_volume = false;
  bool per_track = false;
};
void stream_config(const StreamConfig& config) noexcept;
// About once a second while playing: audio waiting in the plugin, and audio sent
// to the device but not yet played (by the device's reported position).
void buffer_level(std::uint32_t queued_ms, std::uint32_t device_ms) noexcept;
// Once a second per active stream: what held the connection up since the last
// report, and how the sender itself fared.
struct StreamHealth {
  std::uint32_t rtt_ms = 0;
  std::uint32_t retransmitted_bytes = 0;
  std::uint32_t timeouts = 0;
  std::uint32_t receiver_limited_ms = 0;  // the device was not reading
  std::uint32_t network_limited_ms = 0;   // congestion or loss
  std::uint32_t max_late_wake_ms = 0;     // our sender woke this much later than asked
  std::uint32_t waits_for_audio = 0;      // times foobar2000 had nothing for us
};
void stream_health(const StreamHealth& health) noexcept;
// The stream connection ended after `total_bytes` of audio.
void stream_end(std::uint64_t total_bytes) noexcept;

}  // namespace foc::trace
