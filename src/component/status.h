// A live picture of what the output is doing, for the preferences page. The output
// publishes into it about once a second while playing; the page reads a copy when
// it repaints. Nothing here is persisted, and nothing reads it unless the page is
// open.
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/delay_histogram.h"
#include "core/diagnostics/stream_log.h"
#include "core/diagnostics/waste.h"
#include "core/rolling_series.h"
#include "core/sync.h"

namespace foc {

// Ten minutes of one value a second, in ms (saturating at 65535).
inline constexpr std::size_t kStatusSeconds = 600;
using StatusHistory = RollingSeries<std::uint16_t, kStatusSeconds>;

// The sound as the last second sent it (FLAC): its rate, the bits it kept, its blocks.
// One of those seconds, for the Codec page's strips.
struct SoundSecond {
  std::uint32_t kbps = 0;
  std::uint16_t kept_tenths = 0;      // 0: silence
  std::uint16_t source_tenths = 0;    // the bits before the shed
  std::uint16_t headroom_tenths = 0;  // the top bits the sound left unused
  std::uint16_t top_hundreds = 0;     // the shed's analysis top, in 100 Hz (0: lossless)
  std::uint8_t noise_under = 0xFF;    // dB the shed's noise stayed under the music; 0xFF: none added
  std::uint8_t level = 0;             // the adaptive shed's, the second's last block (0: lossless)
  friend bool operator==(const SoundSecond&, const SoundSecond&) = default;
};

struct SoundNow {
  static constexpr std::size_t kSeconds = 30;  // the strips' length

  bool known = false;                 // a FLAC stream has sent sound
  std::uint8_t source_bits = 0;       // the playing track's own, as foobar2000 tells (0: it does not)
  std::uint32_t kbps = 0;             // a second of the sound, as encoded
  std::uint32_t kept_tenths = 0;      // high bits kept a sample, on average, in tenths; 0: silence
  std::uint32_t source_tenths = 0;    // the same before the shed (a 16-bit source's 16 of 24)
  std::uint32_t headroom_tenths = 0;  // the top bits unused (under full scale): the sound
                                      // uses those from under them down to the kept ones
  std::uint32_t bits = 0;             // of the stream's samples
  std::uint32_t pcm_kbps = 0;         // the stream's rate uncompressed: the rate strip's top
  std::uint32_t block = 0;            // frames, the last block
  std::uint32_t top_hz = 0;           // the shed's analysis top, the last block (0: lossless)
  std::uint32_t ceiling_hz = 0;       // its top without a cut
  std::uint32_t lowered_seconds = 0;  // how long the top has been under it (a master's cut)
  std::uint8_t level = 0;             // the adaptive shed's, the last block (0: lossless)
  std::uint8_t noise_under = 0xFF;    // the last second's (SoundSecond::noise_under)
  bool follows = false;               // the shed's top follows the music
  bool variable_blocks = false;       // FLAC's variable block size (the block's frames change)
  std::string note;                   // why its blocks are as they are, if not plain
  std::array<SoundSecond, kSeconds> seconds{};  // the last ones, the newest last
  std::uint32_t seconds_known = 0;              // how many of them are (the last ones)
  friend bool operator==(const SoundNow&, const SoundNow&) = default;
};

// The sound's delivery, live (the figures over the picture): its sample rate, the device buffer in use,
// what the device holds and what waits in the plugin, and the last second's worst delivery delay.
struct DeliveryNow {
  std::uint32_t sample_rate = 0;
  std::uint32_t buffer_ms = 0;     // the device buffer in use (StatusSnapshot::lead_ms)
  std::uint32_t on_device_ms = 0;  // acknowledged by the device, not played
  std::uint32_t waiting_ms = 0;    // in the plugin, not sent
  std::uint32_t last_delay_ms = 0;
  // The connection's round trip in the last second (PcmStream::RoundTrips; mean 0: none read).
  std::uint32_t round_trip_us = 0;
  std::uint32_t round_trip_spread_us = 0;
  bool delay_observed = false;
};

struct StatusSnapshot {
  bool active = false;  // an output exists and has reported
  std::string device;
  std::string state;  // what the device says it is doing
  std::uint32_t sample_rate = 0;
  std::uint32_t bits_per_sample = 0;
  std::uint32_t buffer_ms = 0;  // foobar2000's buffer length, as given to the output
  // The device buffer: as set; as set and held short while the volume slider acts on the samples; where
  // this link has it going (Deepen may raise it); and in use (a start begins shallow and grows to it).
  std::uint32_t lead_configured_ms = 0;
  std::uint32_t lead_base_ms = 0;
  std::uint32_t lead_target_ms = 0;
  std::uint32_t lead_ms = 0;
  std::uint32_t send_interval_ms = 0;
  bool flac = false;            // the stream goes out as FLAC, not WAV
  std::uint32_t queued_ms = 0;  // audio waiting in the plugin
  std::uint32_t device_ms = 0;  // audio sent and not yet played, by the device's reported position
  // The stream's stages, the second's last look (core/timing/buffer_stages.h): acknowledged by the device
  // and not played, on its way to it, in the plugin not yet sent (with a picture: sound and picture
  // together, as far as both reach). And the second's lowest and highest on the device, looked at
  // several times a second (the sender works in sends of the send interval, acknowledged as they come).
  std::uint32_t on_device_ms = 0;
  std::uint32_t in_flight_ms = 0;
  std::uint32_t waiting_ms = 0;
  std::uint32_t on_device_low_ms = 0;
  std::uint32_t on_device_high_ms = 0;
  bool stopped = false;  // the device stopped to buffer in this second (or between its reports)
  // How far past the device's position the picture is made, as the picture's pipeline last told it
  // (once a second while the device plays it), and when (none: not told, or not playing).
  std::int32_t picture_ahead_ms = 0;
  std::chrono::steady_clock::time_point picture_told;
  bool delay_observed = false;      // whether the last second measured anything
  std::uint32_t last_delay_ms = 0;  // worst delivery delay in the last second
  std::uint32_t round_trip_us = 0;  // the last second's round trips: mean (0: none read), spread
  std::uint32_t round_trip_spread_us = 0;
  std::uint32_t worst_delay_ms = 0;  // worst in the rolling window
  DelayHistogram::Counts delays{};   // seconds observed per bucket, rolling window
  // Worst delivery delay of each recent second.
  StatusHistory timeline;
  // Each recent second's lowest and highest on the device, in flight and waiting at its end, and
  // whether it stopped (1).
  StatusHistory device_low_history;
  StatusHistory device_high_history;
  StatusHistory flight_history;
  StatusHistory waiting_history;
  RollingSeries<std::uint8_t, kStatusSeconds> stop_history;
  // Lead changes and stalls, oldest first, each with its clock time.
  std::vector<std::string> events;
  // What drops threw away since foobar2000 started, and the time played (the board's).
  waste::Totals waste;
  SoundNow sound;
};

class StatusBoard {
 public:
  [[nodiscard]] static StatusBoard& instance();

  // The periodic report: everything except timeline and events, which the board
  // keeps. `delay_ms` is appended to the timeline.
  void publish(const StatusSnapshot& report) FOC_EXCLUDES(mutex_);
  void add_event(std::string text) FOC_EXCLUDES(mutex_);
  // Playback ended; the history stays visible.
  void set_inactive() FOC_EXCLUDES(mutex_);
  // A drop threw away this much made and not played (core/diagnostics/waste.h); a second
  // was played.
  void add_drop(double sound_seconds, double picture_seconds) FOC_EXCLUDES(mutex_);
  void add_played_second() FOC_EXCLUDES(mutex_);

  [[nodiscard]] StatusSnapshot snapshot() const FOC_EXCLUDES(mutex_);
  // The same into one kept by the caller (the page): its words and lists reused.
  void snapshot(StatusSnapshot& into) const FOC_EXCLUDES(mutex_);
  // Whether an output exists and has reported - the one thing the resume tracker asks, four
  // times a second (a whole snapshot copied for it was its every allocation).
  [[nodiscard]] bool active() const FOC_EXCLUDES(mutex_);
  // The sound's live figures alone, into one kept by the caller (the Codec page, each second).
  void sound(SoundNow& into) const FOC_EXCLUDES(mutex_);
  // The sound's delivery alone (nothing allocated: the figures over the picture, each second).
  [[nodiscard]] DeliveryNow delivery() const FOC_EXCLUDES(mutex_);
  // The picture's pipeline, once a second: how far past the device's position the picture is made
  // (trace::kNotPlaying: the device does not play it).
  void note_picture_ahead(std::int32_t ahead_ms) FOC_EXCLUDES(mutex_);

  static constexpr std::size_t kTimelineSeconds = kStatusSeconds;
  static constexpr std::size_t kMaxEvents = 12;

 private:
  StatusBoard() = default;

  mutable Mutex mutex_;
  StatusSnapshot current_ FOC_GUARDED_BY(mutex_);
};

// The log of the cast's streams (core/diagnostics/stream_log.h) in %TEMP%: one for the
// process.
[[nodiscard]] StreamLog& stream_log();

}  // namespace foc
