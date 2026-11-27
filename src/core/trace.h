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

// A device connected and started pulling an audio stream.
void stream_start(std::uint32_t sample_rate, std::uint32_t channels, std::uint32_t bits_per_sample) noexcept;
// Once a second per active stream: what went to the device since the last report.
void stream_stats(std::uint64_t bytes, std::uint32_t sends) noexcept;
// The stream connection ended after `total_bytes` of audio.
void stream_end(std::uint64_t total_bytes) noexcept;

}  // namespace foc::trace
