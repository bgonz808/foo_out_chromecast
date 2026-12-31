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
// When nobody is listening an event costs one predictable branch (the SDK's macro tests the
// session's level and keyword before its arguments are evaluated).
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <string_view>

#include "core/diagnostics/moved_bytes.h"

namespace foc::trace {

// Registers / unregisters the provider with the system. Safe to call repeatedly.
void start() noexcept;
void stop() noexcept;

// Told when sessions turn the provider on or off (from ETW's enable callback; and off as
// the provider is unregistered): the component's sampler of Resources
// (diagnostics/resource_sampler.h). Set before start().
using EnableListener = void (*)(bool on, std::chrono::milliseconds period) noexcept;
void set_enable_listener(EnableListener listener) noexcept;

// Told when a session turns the provider on or asks for its state (ETW's capture-state
// request): events written once, earlier in the run, are written again, so a trace begun
// later still has them (Startup, Restart). From ETW's enable callback. Set before start().
using Rundown = void (*)() noexcept;
void set_rundown(Rundown write_again) noexcept;

// A session that enables the provider with this keyword - and not with every keyword -
// gets Resources ten times a second instead of once (xperf: -on <guid>:0x20). Every other
// event has no keyword: a session gets them all at its level.
inline constexpr std::uint64_t kKeywordResourcesFast = 0x20;

// The process's resources (diagnostics/resource_sampler.h), written only while a session
// has the provider on. Counters are totals since the process (or our DLL) started - a
// rate is the difference of two samples over their times, and a lost sample loses
// nothing; the rest are as they are now.
struct ResourcesSample {
  std::uint32_t period_ms = 0;                         // how often samples come (1000, or 100)
  std::uint64_t process_cycles = 0;                    // total: every thread of the process
  std::uint64_t process_cpu_100ns = 0;                 // total: kernel and user time
  std::uint64_t ours_cpu_100ns = 0;                    // total: our threads (own_threads.h)
  std::uint32_t our_threads = 0;                       // now
  std::uint64_t private_bytes = 0;                     // now: the whole process (Task Manager's commit)
  std::uint64_t working_set_bytes = 0;                 // now
  std::uint32_t page_faults = 0;                       // total: the process's, every kind
  std::uint32_t handles = 0;                           // now
  std::uint32_t gdi_objects = 0;                       // now
  std::uint32_t user_objects = 0;                      // now
  std::uint64_t heap_bytes = 0;                        // now: what our code holds (own_heap.h)
  std::uint64_t heap_blocks = 0;                       // now
  std::uint64_t allocations = 0;                       // total: our code's
  std::uint64_t requested_bytes = 0;                   // total: the room they asked for
  std::array<std::uint64_t, moved::kStages> copied{};  // total: our copies by stage (moved_bytes.h's order)
};
void resources(const ResourcesSample& sample) noexcept;

// foobar2000's start in this run (component/restart/startup_stages.h): ms from its process's
// creation to each stage; -1: not reached yet. Written as the user interface comes up, as
// the library is ready, and again for each session that turns the provider on.
struct Startup {
  std::int32_t components_ms = -1;  // components loaded
  std::int32_t config_ms = -1;      // configuration read
  std::int32_t ui_ms = -1;          // user interface up
  std::int32_t library_ms = -1;     // library ready
};
void startup(const Startup& startup) noexcept;
// foobar2000 restarted in the middle of a cast (component/restart/restart_report.h): the
// Console line that tells it. Written once a run, and again for each session that turns
// the provider on.
void restart(std::string_view line) noexcept;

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

// ---- the cast picture

// What the output decided about the picture for a stream it is starting on `device`:
// "sent", or why not ("switched off", "no visualiser chosen", ...).
void picture_decision(std::string_view device, std::string_view decision) noexcept;
// A picture pipeline started: its visualiser, encoder and format.
void picture_start(std::string_view visualiser, std::string_view encoder, bool hardware, std::uint32_t width,
                   std::uint32_t height, std::uint32_t frames_per_second, std::uint32_t kbps) noexcept;
// It cannot go on: why.
void picture_failed(std::string_view reason) noexcept;
// The hosted visualizer draws at another size (core/video/host/draw_scale.h): eighths of its
// place each way, why, and the share of the pictures wanted it drew (per mille) that decided.
void draw_scale(std::uint32_t eighths, std::string_view why, std::uint32_t width, std::uint32_t height,
                std::uint32_t drew_permille) noexcept;

// Something adapted on purpose (the user, 2026-12-07: "how much modulation is happening and
// when and why?"): which knob - "stride", "fps_step", later "qp", "effort" - from what to what,
// why in words, and the measures that decided (the drawing's and the encoder's mean time a
// picture, µs; the new pictures in the second before).
void adapt(std::string_view knob, std::uint32_t from, std::uint32_t to, std::string_view why,
           std::uint32_t draw_us, std::uint32_t encode_us, std::uint32_t new_pictures) noexcept;

// A keyframe came out of the encoder: its frame in the stream, why (keyframe_policy.h's
// words), its bytes and quantiser (0: not said), frames since the one before.
void keyframe(std::uint64_t frame, std::string_view why, std::uint32_t bytes, std::uint32_t quantiser,
              std::uint64_t since) noexcept;
// The encoded frames' ring got a block, a larger or smaller one, or let its block go
// ("made", "grown", "shrunk", "idled", "let go"): sizes in bytes. A block made has its
// pages touched once as frames fill it - page faults a trace can now put a name to.
void frame_ring(std::string_view what, std::uint64_t before, std::uint64_t after, std::uint64_t in_flight,
                std::uint64_t peak, std::uint64_t expected) noexcept;
// A stream's picture begins (or ends): its number in this pipeline.
void picture_stream(std::uint64_t stream, bool begins) noexcept;
// Once a second while it runs: what the pipeline did in that second.
inline constexpr std::int32_t kNotPlaying = INT32_MIN;  // (PictureSecond::ahead_ms)

struct PictureSecond {
  std::uint32_t frames = 0;     // encoded
  std::uint32_t pictures = 0;   // pictures read from the visualiser and used
  std::uint32_t distinct = 0;   // of those, ones that differed from the one before
  std::uint32_t on_card = 0;    // of those, ones that stayed on the graphics card (zero copy)
  std::uint32_t repeats = 0;    // frames that showed the same picture as the one before
  std::uint32_t catch_up = 0;   // frames made as fast as possible (far behind the sound)
  std::uint32_t behind_ms = 0;  // how far behind the sound's head frames were, at the end
  std::uint32_t longest_read_us = 0;
  std::uint32_t longest_convert_us = 0;
  std::uint32_t longest_encode_us = 0;
  std::uint32_t video_bytes = 0;              // encoded
  std::uint32_t queued = 0;                   // frames waiting for the sender
  std::uint32_t dropped = 0;                  // frames the queue had to drop, in all
  std::uint32_t fragments_without_video = 0;  // in all
  std::uint32_t waited_ms = 0;                // the sound's wait for the picture, in all
  std::uint32_t clock_held_back = 0;          // in all: answers held because the clock was set back
  std::uint32_t clock_jumps = 0;              // in all: the clock set forward by more than a frame
  std::uint32_t largest_clock_step_us = 0;    // ever, between two answers in a row
  // In all, over all hosted visualizers: pictures presented and taken, presents of no
  // hosted window's size, and questions answered "shown" whose true answer was not.
  std::uint32_t presents = 0;
  std::uint32_t taken = 0;
  std::uint32_t unmatched = 0;
  std::uint32_t shown_questions = 0;
  std::uint32_t answers_changed = 0;
  std::uint32_t present_failures = 0;  // in all
  std::uint32_t last_failure = 0;      // HRESULT
  std::uint32_t clock_reads = 0;       // in all: times the visualizer asked the time
  std::uint32_t clock_ms = 0;          // the last time it was told, ms into the stream
  std::uint32_t sound_restarts = 0;    // in all
  std::uint32_t feeds = 0;             // in all
  std::uint32_t sessions = 0;          // our elements in that copy now
  // Of the repeats, frames held to keep time: behind the sound with the encoder still
  // busy with the picture before (frames on demand).
  std::uint32_t kept_time = 0;
  // The other repeats, by why: nothing new to show; too late for the device (given up);
  // the stream too heavy (the rate guard holds every other picture); the clock passed them.
  std::uint32_t held_unchanged = 0;
  std::uint32_t held_late = 0;
  std::uint32_t held_heavy = 0;
  std::uint32_t held_passed = 0;
  std::uint32_t held_paced = 0;  // the frames between, while 1 frame in `stride` gets a new picture
  std::uint32_t stride = 1;
  // Frames that changed what the device shows (the rest held or the same picture again),
  // and the longest stretch of the stream without one, ending in this second (ms).
  std::uint32_t new_pictures = 0;
  std::uint32_t still_ms = 0;
  // How far ahead of what the device needs next the picture was made, at the end (ms;
  // negative: behind it - frames given up); kNotPlaying while the device does not play.
  std::int32_t ahead_ms = kNotPlaying;
  // The pictures a second the encoder takes while pictures wait for it (0: it keeps up).
  std::uint32_t encoder_pace = 0;
};
void picture_second(const PictureSecond& second) noexcept;

// A part of the picture was set up (or let go of): which, and how long it took
// (core/timing/life_stages.h).
void life_stage(std::string_view part, bool set_up, std::uint32_t micros) noexcept;
// A stream's picture began this long after the one before it ended.
void stream_gap(std::uint32_t milliseconds) noexcept;
// A part of ours changed state (core/diagnostics/holdings.h): which, from what to what
// (the same: something happened to it), why, and how long it had been in the state
// before. With LifeStage beside it: what waited for what, and for how long.
void holding(std::string_view part, std::string_view from, std::string_view to, std::string_view why,
             std::uint32_t after_ms) noexcept;

}  // namespace foc::trace
