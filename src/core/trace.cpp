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

void art_loaded(std::uint32_t bytes, std::uint32_t load_ms) noexcept {
  TraceLoggingWrite(g_provider, "ArtLoaded", TraceLoggingUInt32(bytes, "Bytes"),
                    TraceLoggingUInt32(load_ms, "LoadMs"));
}

void art_served(std::uint32_t bytes, std::uint32_t wait_ms, std::uint32_t send_ms, bool complete) noexcept {
  TraceLoggingWrite(g_provider, "ArtServed", TraceLoggingUInt32(bytes, "Bytes"),
                    TraceLoggingUInt32(wait_ms, "WaitMs"), TraceLoggingUInt32(send_ms, "SendMs"),
                    TraceLoggingBool(complete, "Complete"));
}

void start_released(std::uint32_t held_ms, std::uint32_t sent_ms) noexcept {
  TraceLoggingWrite(g_provider, "StartReleased", TraceLoggingUInt32(held_ms, "HeldMs"),
                    TraceLoggingUInt32(sent_ms, "SentMs"));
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

void stream_config(const StreamConfig& config) noexcept {
  TraceLoggingWrite(
      g_provider, "StreamConfig", TraceLoggingUInt32(config.sample_rate, "SampleRate"),
      TraceLoggingUInt32(config.bits_per_sample, "Bits"), TraceLoggingUInt32(config.buffer_ms, "BufferMs"),
      TraceLoggingUInt32(config.lead_ms, "LeadMs"),
      TraceLoggingUInt32(config.send_interval_ms, "SendIntervalMs"),
      TraceLoggingUInt32(config.position_check_s, "PositionCheckS"),
      TraceLoggingUInt32(config.attenuation_db, "AttenuationDb"),
      TraceLoggingBool(config.device_volume, "DeviceVolume"), TraceLoggingBool(config.per_track, "PerTrack"));
}

void buffer_level(std::uint32_t queued_ms, std::uint32_t device_ms) noexcept {
  TraceLoggingWrite(g_provider, "BufferLevel", TraceLoggingUInt32(queued_ms, "QueuedMs"),
                    TraceLoggingUInt32(device_ms, "DeviceMs"));
}

void stream_health(const StreamHealth& health) noexcept {
  TraceLoggingWrite(g_provider, "StreamHealth", TraceLoggingUInt32(health.rtt_ms, "RttMs"),
                    TraceLoggingUInt32(health.retransmitted_bytes, "RetransmittedBytes"),
                    TraceLoggingUInt32(health.timeouts, "Timeouts"),
                    TraceLoggingUInt32(health.receiver_limited_ms, "ReceiverLimitedMs"),
                    TraceLoggingUInt32(health.network_limited_ms, "NetworkLimitedMs"),
                    TraceLoggingUInt32(health.max_late_wake_ms, "MaxLateWakeMs"),
                    TraceLoggingUInt32(health.waits_for_audio, "WaitsForAudio"));
}

void stream_end(std::uint64_t total_bytes) noexcept {
  TraceLoggingWrite(g_provider, "StreamEnd", TraceLoggingUInt64(total_bytes, "TotalBytes"));
}

void picture_decision(std::string_view device, std::string_view decision) noexcept {
  TraceLoggingWrite(g_provider, "PictureDecision",
                    TraceLoggingCountedUtf8String(device.data(), length_of(device), "Device"),
                    TraceLoggingCountedUtf8String(decision.data(), length_of(decision), "Decision"));
}

void picture_start(std::string_view visualiser, std::string_view encoder, bool hardware, std::uint32_t width,
                   std::uint32_t height, std::uint32_t frames_per_second, std::uint32_t kbps) noexcept {
  TraceLoggingWrite(g_provider, "PictureStart",
                    TraceLoggingCountedUtf8String(visualiser.data(), length_of(visualiser), "Visualizer"),
                    TraceLoggingCountedUtf8String(encoder.data(), length_of(encoder), "Encoder"),
                    TraceLoggingBool(hardware, "Hardware"), TraceLoggingUInt32(width, "Width"),
                    TraceLoggingUInt32(height, "Height"),
                    TraceLoggingUInt32(frames_per_second, "FramesPerSecond"),
                    TraceLoggingUInt32(kbps, "Kbps"));
}

void picture_failed(std::string_view reason) noexcept {
  TraceLoggingWrite(g_provider, "PictureFailed",
                    TraceLoggingCountedUtf8String(reason.data(), length_of(reason), "Reason"));
}

void life_stage(std::string_view part, bool set_up, std::uint32_t micros) noexcept {
  TraceLoggingWrite(g_provider, "LifeStage", TraceLoggingCountedUtf8String(part.data(), length_of(part), "Part"),
                    TraceLoggingBool(set_up, "SetUp"), TraceLoggingUInt32(micros, "Micros"));
}

void stream_gap(std::uint32_t milliseconds) noexcept {
  TraceLoggingWrite(g_provider, "StreamGap", TraceLoggingUInt32(milliseconds, "Milliseconds"));
}

void holding(std::string_view part, std::string_view from, std::string_view to, std::string_view why,
             std::uint32_t after_ms) noexcept {
  TraceLoggingWrite(g_provider, "Holding", TraceLoggingCountedUtf8String(part.data(), length_of(part), "Part"),
                    TraceLoggingCountedUtf8String(from.data(), length_of(from), "From"),
                    TraceLoggingCountedUtf8String(to.data(), length_of(to), "To"),
                    TraceLoggingCountedUtf8String(why.data(), length_of(why), "Why"),
                    TraceLoggingUInt32(after_ms, "AfterMs"));
}

void picture_stream(std::uint64_t stream, bool begins) noexcept {
  TraceLoggingWrite(g_provider, "PictureStream", TraceLoggingUInt64(stream, "Stream"),
                    TraceLoggingBool(begins, "Begins"));
}

void picture_second(const PictureSecond& second) noexcept {
  TraceLoggingWrite(
      g_provider, "PictureSecond", TraceLoggingUInt32(second.frames, "Frames"),
      TraceLoggingUInt32(second.pictures, "Pictures"), TraceLoggingUInt32(second.distinct, "Distinct"),
      TraceLoggingUInt32(second.repeats, "Repeats"), TraceLoggingUInt32(second.catch_up, "CatchUp"),
      TraceLoggingUInt32(second.behind_ms, "BehindMs"),
      TraceLoggingUInt32(second.longest_read_us, "LongestReadUs"),
      TraceLoggingUInt32(second.longest_convert_us, "LongestConvertUs"),
      TraceLoggingUInt32(second.longest_encode_us, "LongestEncodeUs"),
      TraceLoggingUInt32(second.video_bytes, "VideoBytes"), TraceLoggingUInt32(second.queued, "Queued"),
      TraceLoggingUInt32(second.dropped, "Dropped"),
      TraceLoggingUInt32(second.fragments_without_video, "FragmentsWithoutVideo"),
      TraceLoggingUInt32(second.waited_ms, "WaitedMs"),
      TraceLoggingUInt32(second.clock_held_back, "ClockHeldBack"),
      TraceLoggingUInt32(second.clock_jumps, "ClockJumps"),
      TraceLoggingUInt32(second.largest_clock_step_us, "LargestClockStepUs"),
      TraceLoggingUInt32(second.presents, "Presents"), TraceLoggingUInt32(second.taken, "Taken"),
      TraceLoggingUInt32(second.unmatched, "Unmatched"),
      TraceLoggingUInt32(second.shown_questions, "ShownQuestions"),
      TraceLoggingUInt32(second.answers_changed, "AnswersChanged"),
      TraceLoggingUInt32(second.present_failures, "PresentFailures"),
      TraceLoggingHexUInt32(second.last_failure, "LastFailure"),
      TraceLoggingUInt32(second.clock_reads, "ClockReads"), TraceLoggingUInt32(second.clock_ms, "ClockMs"),
      TraceLoggingUInt32(second.sound_restarts, "SoundRestarts"), TraceLoggingUInt32(second.feeds, "Feeds"),
      TraceLoggingUInt32(second.sessions, "Sessions"), TraceLoggingUInt32(second.kept_time, "KeptTime"),
      TraceLoggingUInt32(second.held_unchanged, "HeldUnchanged"), TraceLoggingUInt32(second.held_late, "HeldLate"),
      TraceLoggingUInt32(second.held_heavy, "HeldHeavy"), TraceLoggingUInt32(second.held_passed, "HeldPassed"),
      TraceLoggingUInt32(second.held_paced, "HeldPaced"), TraceLoggingUInt32(second.stride, "Stride"),
      TraceLoggingUInt32(second.new_pictures, "NewPictures"), TraceLoggingUInt32(second.still_ms, "StillMs"),
      TraceLoggingInt32(second.ahead_ms, "AheadOfNeedMs"), TraceLoggingUInt32(second.encoder_pace, "EncoderPace"));
}

}  // namespace foc::trace

#ifdef __clang__
#pragma clang diagnostic pop
#endif
// NOLINTEND
