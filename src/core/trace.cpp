#include "trace.h"

#include <Windows.h>

#include <TraceLoggingProvider.h>
#include <winmeta.h>

#include <atomic>
#include <chrono>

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
std::atomic<foc::trace::EnableListener> g_listener{nullptr};
std::atomic<foc::trace::Rundown> g_rundown{nullptr};

void rundown() noexcept {
  if (const foc::trace::Rundown write_again = g_rundown.load(); write_again != nullptr) {
    write_again();
  }
}

// A session turned the provider on or off (or changed what it asks): the sampler of
// Resources follows - on while any session has it on, ten times a second if the one that
// turned it on asked for kKeywordResourcesFast alone. Turned on, or asked for its state:
// the events written once are written again (set_rundown).
void NTAPI on_enable(LPCGUID /*source*/, ULONG is_enabled, UCHAR /*level*/, ULONGLONG any_keyword,
                     ULONGLONG /*all_keywords*/, PEVENT_FILTER_DESCRIPTOR /*filter*/, PVOID /*context*/) {
  constexpr ULONG kCaptureState = 2;  // (EVENT_CONTROL_CODE_CAPTURE_STATE: nothing changes)
  if (is_enabled == kCaptureState) {
    rundown();
    return;
  }
  constexpr std::chrono::milliseconds kSecond{1000};
  constexpr std::chrono::milliseconds kFast{100};
  const bool fast = is_enabled != 0 && (any_keyword & foc::trace::kKeywordResourcesFast) != 0 &&
                    any_keyword != ~ULONGLONG{0};
  if (const foc::trace::EnableListener listener = g_listener.load(); listener != nullptr) {
    listener(TraceLoggingProviderEnabled(g_provider, 0, 0) != FALSE, fast ? kFast : kSecond);
  }
  if (is_enabled != 0) {
    rundown();
  }
}

ULONG length_of(std::string_view text) noexcept {
  return static_cast<ULONG>(text.size());
}

}  // namespace

namespace foc::trace {

void start() noexcept {
  if (g_registrations.fetch_add(1) == 0) {
    TraceLoggingRegisterEx(g_provider, &on_enable, nullptr);
  }
}

void stop() noexcept {
  if (g_registrations.fetch_sub(1) == 1) {
    if (const EnableListener listener = g_listener.load(); listener != nullptr) {
      listener(false, std::chrono::milliseconds{0});  // (no sample is being written as the provider goes)
    }
    TraceLoggingUnregister(g_provider);
  }
}

void set_enable_listener(EnableListener listener) noexcept {
  g_listener.store(listener);
}

void set_rundown(Rundown write_again) noexcept {
  g_rundown.store(write_again);
}

void startup(const Startup& startup) noexcept {
  TraceLoggingWrite(g_provider, "Startup", TraceLoggingLevel(WINEVENT_LEVEL_INFO),
                    TraceLoggingInt32(startup.components_ms, "ComponentsMs"),
                    TraceLoggingInt32(startup.config_ms, "ConfigMs"),
                    TraceLoggingInt32(startup.ui_ms, "UiMs"),
                    TraceLoggingInt32(startup.library_ms, "LibraryMs"));
}

void restart(std::string_view line) noexcept {
  TraceLoggingWrite(g_provider, "Restart", TraceLoggingLevel(WINEVENT_LEVEL_INFO),
                    TraceLoggingCountedUtf8String(line.data(), length_of(line), "Line"));
}

void resources(const ResourcesSample& sample) noexcept {
  TraceLoggingWrite(g_provider, "Resources", TraceLoggingLevel(WINEVENT_LEVEL_INFO),
                    TraceLoggingUInt32(sample.period_ms, "PeriodMs"),
                    TraceLoggingUInt64(sample.process_cycles, "ProcessCycles"),
                    TraceLoggingUInt64(sample.process_cpu_100ns, "ProcessCpu100ns"),
                    TraceLoggingUInt64(sample.ours_cpu_100ns, "OursCpu100ns"),
                    TraceLoggingUInt32(sample.our_threads, "OurThreads"),
                    TraceLoggingUInt64(sample.private_bytes, "PrivateBytes"),
                    TraceLoggingUInt64(sample.working_set_bytes, "WorkingSetBytes"),
                    TraceLoggingUInt32(sample.page_faults, "PageFaults"),
                    TraceLoggingUInt32(sample.handles, "Handles"),
                    TraceLoggingUInt32(sample.gdi_objects, "GdiObjects"),
                    TraceLoggingUInt32(sample.user_objects, "UserObjects"),
                    TraceLoggingUInt64(sample.heap_bytes, "HeapBytes"),
                    TraceLoggingUInt64(sample.heap_blocks, "HeapBlocks"),
                    TraceLoggingUInt64(sample.allocations, "Allocations"),
                    TraceLoggingUInt64(sample.requested_bytes, "RequestedBytes"),
                    TraceLoggingUInt64FixedArray(sample.copied.data(),
                                                 static_cast<UINT16>(sample.copied.size()), "CopiedByStage"));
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

void keyframe(std::uint64_t frame, std::string_view why, std::uint32_t bytes, std::uint32_t quantiser,
              std::uint64_t since) noexcept {
  TraceLoggingWrite(g_provider, "Keyframe", TraceLoggingUInt64(frame, "Frame"),
                    TraceLoggingCountedUtf8String(why.data(), length_of(why), "Why"),
                    TraceLoggingUInt32(bytes, "Bytes"), TraceLoggingUInt32(quantiser, "Quantiser"),
                    TraceLoggingUInt64(since, "FramesSince"));
}

void draw_scale(std::uint32_t eighths, std::string_view why, std::uint32_t width, std::uint32_t height,
                std::uint32_t drew_permille) noexcept {
  TraceLoggingWrite(g_provider, "DrawScale", TraceLoggingUInt32(eighths, "Eighths"),
                    TraceLoggingCountedUtf8String(why.data(), length_of(why), "Why"),
                    TraceLoggingUInt32(width, "Width"), TraceLoggingUInt32(height, "Height"),
                    TraceLoggingUInt32(drew_permille, "DrewPermille"));
}

void adapt(std::string_view knob, std::uint32_t from, std::uint32_t to, std::string_view why,
           std::uint32_t draw_us, std::uint32_t encode_us, std::uint32_t new_pictures) noexcept {
  TraceLoggingWrite(g_provider, "Adapt", TraceLoggingCountedUtf8String(knob.data(), length_of(knob), "Knob"),
                    TraceLoggingUInt32(from, "From"), TraceLoggingUInt32(to, "To"),
                    TraceLoggingCountedUtf8String(why.data(), length_of(why), "Why"),
                    TraceLoggingUInt32(draw_us, "DrawUs"), TraceLoggingUInt32(encode_us, "EncodeUs"),
                    TraceLoggingUInt32(new_pictures, "NewPictures"));
}

void frame_ring(std::string_view what, std::uint64_t before, std::uint64_t after, std::uint64_t in_flight,
                std::uint64_t peak, std::uint64_t expected) noexcept {
  TraceLoggingWrite(g_provider, "FrameRing",
                    TraceLoggingCountedUtf8String(what.data(), length_of(what), "What"),
                    TraceLoggingUInt64(before, "BeforeBytes"), TraceLoggingUInt64(after, "AfterBytes"),
                    TraceLoggingUInt64(in_flight, "InFlightBytes"), TraceLoggingUInt64(peak, "PeakBytes"),
                    TraceLoggingUInt64(expected, "ExpectedBytes"));
}

void life_stage(std::string_view part, bool set_up, std::uint32_t micros) noexcept {
  TraceLoggingWrite(g_provider, "LifeStage",
                    TraceLoggingCountedUtf8String(part.data(), length_of(part), "Part"),
                    TraceLoggingBool(set_up, "SetUp"), TraceLoggingUInt32(micros, "Micros"));
}

void stream_gap(std::uint32_t milliseconds) noexcept {
  TraceLoggingWrite(g_provider, "StreamGap", TraceLoggingUInt32(milliseconds, "Milliseconds"));
}

void holding(std::string_view part, std::string_view from, std::string_view to, std::string_view why,
             std::uint32_t after_ms) noexcept {
  TraceLoggingWrite(g_provider, "Holding",
                    TraceLoggingCountedUtf8String(part.data(), length_of(part), "Part"),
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
      TraceLoggingUInt32(second.held_unchanged, "HeldUnchanged"),
      TraceLoggingUInt32(second.held_late, "HeldLate"), TraceLoggingUInt32(second.held_heavy, "HeldHeavy"),
      TraceLoggingUInt32(second.held_passed, "HeldPassed"),
      TraceLoggingUInt32(second.held_paced, "HeldPaced"), TraceLoggingUInt32(second.stride, "Stride"),
      TraceLoggingUInt32(second.new_pictures, "NewPictures"), TraceLoggingUInt32(second.still_ms, "StillMs"),
      TraceLoggingInt32(second.ahead_ms, "AheadOfNeedMs"),
      TraceLoggingUInt32(second.encoder_pace, "EncoderPace"));
}

}  // namespace foc::trace

#ifdef __clang__
#pragma clang diagnostic pop
#endif
// NOLINTEND
