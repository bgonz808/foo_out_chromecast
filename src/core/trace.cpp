#include "trace.h"

#include <Windows.h>

#include <TraceLoggingProvider.h>

#include <atomic>

// The TraceLogging macros expand to SDK-internal code (section pragmas, C-style
// casts, reserved identifiers) that this project's own rules would reject.
// NOLINTBEGIN
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif

namespace {

// {8dc9c1ef-3e87-4413-abb3-718295454a3a}
TRACELOGGING_DEFINE_PROVIDER(g_provider, "foo_out_chromecast",
                             (0x8dc9c1ef, 0x3e87, 0x4413, 0xab, 0xb3, 0x71, 0x82, 0x95, 0x45, 0x4a, 0x3a));

std::atomic<int> g_registrations{0};

ULONG length_of(std::string_view text) noexcept {
  return static_cast<ULONG>(text.size());
}

}  // namespace

namespace foc::trace {

void start() noexcept {
  if (g_registrations.fetch_add(1) == 0) {
    TraceLoggingRegister(g_provider);
  }
}

void stop() noexcept {
  if (g_registrations.fetch_sub(1) == 1) {
    TraceLoggingUnregister(g_provider);
  }
}

void session_phase(std::string_view device, std::string_view phase) noexcept {
  TraceLoggingWrite(g_provider, "SessionPhase",
                    TraceLoggingCountedUtf8String(device.data(), length_of(device), "Device"),
                    TraceLoggingCountedUtf8String(phase.data(), length_of(phase), "Phase"));
}

void load(std::string_view device, std::string_view path) noexcept {
  TraceLoggingWrite(g_provider, "Load",
                    TraceLoggingCountedUtf8String(device.data(), length_of(device), "Device"),
                    TraceLoggingCountedUtf8String(path.data(), length_of(path), "Path"));
}

void media_status(std::string_view device, std::string_view state, double position_seconds) noexcept {
  TraceLoggingWrite(g_provider, "MediaStatus",
                    TraceLoggingCountedUtf8String(device.data(), length_of(device), "Device"),
                    TraceLoggingCountedUtf8String(state.data(), length_of(state), "State"),
                    TraceLoggingFloat64(position_seconds, "PositionSeconds"));
}

void flush() noexcept {
  TraceLoggingWrite(g_provider, "Flush");
}

void first_audio() noexcept {
  TraceLoggingWrite(g_provider, "FirstAudio");
}

void pacing(bool enabled) noexcept {
  TraceLoggingWrite(g_provider, "Pacing", TraceLoggingBool(enabled, "Enabled"));
}

void load_deferred(std::string_view device) noexcept {
  TraceLoggingWrite(g_provider, "LoadDeferred",
                    TraceLoggingCountedUtf8String(device.data(), length_of(device), "Device"));
}

void stream_start(std::uint32_t sample_rate, std::uint32_t channels, std::uint32_t bits_per_sample) noexcept {
  TraceLoggingWrite(g_provider, "StreamStart", TraceLoggingUInt32(sample_rate, "SampleRate"),
                    TraceLoggingUInt32(channels, "Channels"),
                    TraceLoggingUInt32(bits_per_sample, "BitsPerSample"));
}

void stream_stats(std::uint64_t bytes, std::uint32_t sends) noexcept {
  TraceLoggingWrite(g_provider, "StreamStats", TraceLoggingUInt64(bytes, "Bytes"),
                    TraceLoggingUInt32(sends, "Sends"));
}

void stream_end(std::uint64_t total_bytes) noexcept {
  TraceLoggingWrite(g_provider, "StreamEnd", TraceLoggingUInt64(total_bytes, "TotalBytes"));
}

}  // namespace foc::trace

#ifdef __clang__
#pragma clang diagnostic pop
#endif
// NOLINTEND
