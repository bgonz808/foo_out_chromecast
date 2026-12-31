// The audio path between foobar2000 and a Cast device.
//
// A Cast device pulls its audio over HTTP. PcmStream is the hand-off point: the
// output thread writes floating-point samples in, an HTTP connection thread reads
// WAV bytes out. It is a bounded ring buffer of ready-to-send PCM with two extras:
//
//  * pacing  - bytes are released no faster than real time plus a fixed lead, so the
//              device's own buffer (and with it the audible latency) stays bounded
//              instead of growing to whatever the receiver is willing to read ahead.
//              Released in batches (50 ms by default): the device buffers seconds, so it
//              cannot tell, and the sending thread wakes ~20 times a second instead
//              of once per write;
//  * takeover - a device may reconnect mid-stream; the newest connection becomes the
//              sole reader and the older one is told to stop.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "attributes.h"
#include "core/flac/encoder.h"
#include "core/sound/shed.h"
#include "net.h"
#include "sync.h"

namespace foc::video {
class VideoFrames;
}  // namespace foc::video

namespace foc {

struct PcmFormat {
  std::uint32_t sample_rate = 0;
  std::uint16_t channels = 0;
  std::uint16_t bits_per_sample = 0;  // 16 or 24

  [[nodiscard]] constexpr std::size_t bytes_per_frame() const noexcept {
    return static_cast<std::size_t>(channels) * (bits_per_sample / 8U);
  }
  [[nodiscard]] constexpr bool valid() const noexcept {
    return sample_rate > 0 && channels > 0 && (bits_per_sample == 16 || bits_per_sample == 24);
  }
  bool operator==(const PcmFormat&) const = default;
};

// The FLAC encoder's format for this sound: lossless in long blocks, or - `shed` on - shed in short
// blocks (sound shedding: core/sound/shed.h).
[[nodiscard]] FlacEncoder::Format flac_format(const PcmFormat& format, sound::Shed shed) noexcept;

// RIFF/WAVE header announcing a stream of unknown (maximal) length.
// `extensible` writes the WAVE_FORMAT_EXTENSIBLE form, which the format's own rules
// require above 16 bits; the plain form is what most players accept anyway.
[[nodiscard]] std::vector<std::byte> make_wav_header(const PcmFormat& format, bool extensible = false);

// Converts interleaved floating-point samples (nominal range [-1, 1]) to
// little-endian signed PCM, appending to `out`. Out-of-range input is clipped; NaN
// becomes silence. Both widths exist because foobar2000 uses 32-bit samples in its
// x86 build and 64-bit samples in its x64/ARM64EC builds.
// `gain` is applied in the same pass (1.0 = unchanged), so a digital volume control
// costs nothing extra.
void convert_float_to_pcm(std::span<const float> samples, unsigned bits_per_sample,
                          std::vector<std::byte>& out, double gain = 1.0);
void convert_float_to_pcm(std::span<const double> samples, unsigned bits_per_sample,
                          std::vector<std::byte>& out, double gain = 1.0);

// Small enough to be invisible next to the seconds a device buffers, large enough
// that the sending thread wakes about 20 times a second.
inline constexpr std::chrono::milliseconds kDefaultSendInterval{50};

class PcmStream {
 public:
  using Clock = std::chrono::steady_clock;

  struct Options {
    // Ring capacity, in frames.
    std::size_t capacity_frames = 0;
    // How far ahead of real time the reader may run, in frames. 0 disables pacing.
    std::size_t lead_frames = 0;
    // Playing time released per send while pacing. Longer means fewer wakeups and
    // sends; it must stay well below the lead.
    std::chrono::milliseconds send_interval = kDefaultSendInterval;
    bool extensible_header = false;
    bool flac = false;  // send FLAC instead of WAV
    // While the device buffers (set_pacing(false)), a stream with a picture is let go no further than
    // while held (keep_with_picture): its picture made and a fragment, or real time. Let go, it sent
    // whatever its buffer held - with foobar2000's buffer at 4 s, sound 8-12 s past its picture.
    bool picture_bounds_buffering = true;
    // Sound shedding (a test switch for now): FLAC - and a picture's sound - shed, in short blocks
    // (flac_format). Off: lossless.
    sound::Shed shed{};
  };

  enum class ReadStatus : std::uint8_t {
    Data,       // `count` bytes were produced
    Timeout,    // nothing available within the timeout; try again
    End,        // finish() was called and everything has been delivered
    Aborted,    // abort() was called
    Superseded  // a newer reader took over the stream
  };
  struct ReadResult {
    ReadStatus status = ReadStatus::Timeout;
    std::size_t count = 0;
  };

  // `video`, if given, is a picture to go with the sound: the stream is then sent as
  // a video stream (fragmented MP4) carrying those frames beside the sound as
  // lossless FLAC, whatever the options say about FLAC. The sound itself, and
  // everything about its pacing, is the same either way.
  PcmStream(const PcmFormat& format, const Options& options,
            std::shared_ptr<video::VideoFrames> video = nullptr);

  [[nodiscard]] const PcmFormat& format() const noexcept FOC_LIFETIMEBOUND { return format_; }
  // FLAC when the stream was created so, else WAV. The audio is the same either
  // way; FLAC is encoded as the stream is sent.
  [[nodiscard]] bool flac() const noexcept { return flac_; }
  // The shed it began with (Options), at the level and tuning of the latest retune_shed.
  [[nodiscard]] sound::Shed shed() const FOC_EXCLUDES(mutex_);
  // The adaptive shed's level and tuning from the encoder's next block on (a running stream's Apply:
  // component/settings_scope.h); the blocks stay as they began (FlacEncoder::retune_shed).
  void retune_shed(std::uint8_t level, sound::ShedTuning tuning) FOC_EXCLUDES(mutex_);
  // How many times it was retuned: an encoder that saw fewer takes shed() again.
  [[nodiscard]] std::uint32_t shed_retunes() const noexcept {
    return shed_retunes_.load(std::memory_order_acquire);
  }
  [[nodiscard]] std::string_view content_type() const noexcept {
    if (video_ != nullptr) {
      return "video/mp4";
    }
    return flac_ ? "audio/flac" : "audio/wav";
  }
  // The picture that goes with the sound, if any.
  [[nodiscard]] const std::shared_ptr<video::VideoFrames>& video() const noexcept FOC_LIFETIMEBOUND {
    return video_;
  }
  // What goes out before any audio.
  [[nodiscard]] std::vector<std::byte> header() const;

  // ---- producer side (never blocks)

  // Frames that can be written right now.
  [[nodiscard]] std::size_t writable_frames() const FOC_EXCLUDES(mutex_);
  // Appends interleaved samples; whole frames beyond the free space are dropped and
  // the number of frames actually accepted is returned.
  // `gain` scales the samples during conversion (1.0 = unchanged).
  std::size_t write(std::span<const float> interleaved, double gain = 1.0) FOC_EXCLUDES(mutex_);
  std::size_t write(std::span<const double> interleaved, double gain = 1.0) FOC_EXCLUDES(mutex_);
  // No more data will be written; readers get End once the ring drains.
  void finish() FOC_EXCLUDES(mutex_);
  // Discards buffered data and makes every reader stop immediately.
  void abort() FOC_EXCLUDES(mutex_);
  // No more data will be written, and what is buffered goes out at once, whatever the lead:
  // the stream's orderly end as its owner goes away (foobar2000 closing in the middle of a
  // cast). The connection says when it has ended it (ended()).
  void finish_at_once() FOC_EXCLUDES(mutex_);
  void note_ended() noexcept { ended_.store(true, std::memory_order_release); }
  [[nodiscard]] bool ended() const noexcept { return ended_.load(std::memory_order_acquire); }
  // A bridge over a restart is being filled (core/timing/restart_bridge.h): every delivery
  // wakes the owner, as while a start is held, so the ring is refilled as fast as it drains.
  void set_bridging(bool on) noexcept { bridging_.store(on, std::memory_order_relaxed); }
  // Pausing freezes the pacing clock so a paused device does not earn read-ahead.
  void set_paused(bool paused) FOC_EXCLUDES(mutex_);
  // A device that stopped mid-stream to buffer (a stall) earns no read-ahead either: the
  // pacing clock stands still through it, as in a pause. It ran on through stalls, and
  // after one the device was let hold its lead and the stall as well (51.6 s after a 70 s
  // stall; 11.3 s with a 5 s lead after a 4 s one) - past the lead digital volume keeps
  // short, thrown away by the next seek, and fetched in a burst the picture could not
  // keep up with.
  void set_stalled(bool stalled) FOC_EXCLUDES(mutex_);
  // The device begins playing the stream now: the pacing clock counts from here, not from
  // the reader's first fetch. A stream loaded paused is fetched while it is held (2.5 s
  // of it at a start, measured on the mock TV, 2026-12-20), and counted from the fetch
  // that time was read-ahead the device was let hold for as long as the stream ran: 5.6 s
  // ahead with a 3 s lead.
  void restart_clock() FOC_EXCLUDES(mutex_);
  // A stream queued behind another is fetched by the device ahead and played later: its
  // pacing clock waits until restart_clock(), as it is played. Counted from the fetch, each
  // stream of one-stream-per-track had the device hold more than the one before (3.5, 6.3,
  // 9.2 s with a 3 s lead, on the mock TV, 2026-12-20): what the device holds of one is sent
  // while it plays the one before, and so the next is fetched sooner. Waiting, the device is
  // let have the lead of it.
  void wait_to_play() FOC_EXCLUDES(mutex_);
  [[nodiscard]] bool waiting_to_play() const FOC_EXCLUDES(mutex_);
  // A stream loaded paused, held until the device is told to play (restart_clock ends it):
  // meanwhile its sound goes no further than its picture made, or than real time from the
  // fetch where that is more - the device is given the two together, and the sound never
  // waits on a picture that is slow to come. Let run, the sound went ahead in a rush and the
  // picture was made behind it: 5.9 s of sound to 3.9 s of picture as the device was told to
  // play (2160p60, on the mock TV, 2026-12-21). A fragment carries one stretch of both, so
  // the picture the device then holds is its lead less the difference, and paced to the
  // lead the sends stopped for 3.7 s at once. (A paced stream only; one without pacing takes
  // what there is.)
  void keep_with_picture() FOC_EXCLUDES(mutex_);
  // How far past its picture made the sound may go, kept: a fragment. Kept to the picture
  // itself, what was made went out a send late, and where the bytes decide a start it came
  // 0.5-1.0 s later (projectM, 1080p60 at 8 Mbit/s, on the mock TV, 2026-12-21).
  static constexpr std::chrono::seconds kKeptPast{1};
  // What the fragments sent so far carry, in frames of the sound: their sound's end and their
  // picture's (the sending side reports it with each send). The device plays the lesser of
  // the two, so where the picture is behind, the picture made and waiting behind the sound
  // is let go - up to kMostPictureCredit; never more sound for a picture not made yet. At a
  // start the picture is made behind the sound, and paced by the sound alone the sends
  // stopped while the picture the device was to play ran out: it stopped to buffer 6 s in,
  // holding 2.2 s more sound than picture (on the mock TV, 2026-12-20).
  void note_sent_ends(std::uint64_t sound, std::uint64_t picture) FOC_EXCLUDES(mutex_);
  static constexpr std::chrono::seconds kMostPictureCredit{4};
  // What the FLAC encoder carried so far (FlacEncoder::Tally), told by the connection after each
  // send; read once a second for the live figures (the encoder is the connection's own).
  void note_sound(const FlacEncoder::Tally& tally) FOC_EXCLUDES(mutex_);
  [[nodiscard]] FlacEncoder::Tally sound_tally() const FOC_EXCLUDES(mutex_);
  // Suspends or restores pacing. While suspended the reader may take everything
  // that is buffered. A device that is trying to play but is not playing wants a
  // deep buffer before it (re)starts; drip-feeding it at real-time speed turns a
  // brief stumble into a stall of many seconds. Returns true if the state changed.
  bool set_pacing(bool enabled) FOC_EXCLUDES(mutex_);

  [[nodiscard]] std::uint64_t frames_written() const FOC_EXCLUDES(mutex_);
  // Frames handed to a reader so far (i.e. sent towards the device).
  [[nodiscard]] std::uint64_t frames_read() const FOC_EXCLUDES(mutex_);
  // How far the device could play what was handed to the connection: frames_read(); with a picture, what
  // the fragments carry (note_sent_ends - the muxer holds sound read until its pictures come).
  [[nodiscard]] std::uint64_t frames_sent() const FOC_EXCLUDES(mutex_);
  // What the device has in full: the sender says so once the device has acknowledged a send's
  // last byte (stream_server.cpp: AckedSends) - this many of the stream's sound frames and, with a
  // picture, of its picture's frames, in all. (frames_read() runs ahead of it by what is on its way.)
  struct Delivered {
    std::uint64_t sound_frames = 0;
    std::uint64_t picture_frames = 0;
    std::uint64_t bytes = 0;  // of this send; in delivered(): of all of them
    std::uint64_t reach = 0;  // how far the device can play with it (buffer_stages::reach), stream frames
  };
  void note_delivered(Delivered so_far) noexcept {
    delivered_sound_.store(so_far.sound_frames, std::memory_order_relaxed);
    delivered_picture_.store(so_far.picture_frames, std::memory_order_relaxed);
    delivered_reach_.store(so_far.reach, std::memory_order_relaxed);
    delivered_bytes_.fetch_add(so_far.bytes, std::memory_order_relaxed);
    wake_owner();
  }
  // A start's filler (stream_server.cpp: send_filler): a box the device skips, sent so that a stream whose
  // picture is too plain to be large reaches the bytes the device waits for before it plays
  // (start_rules.h: kPictureStartBytes) without being made larger. Planned by the owner as the start is
  // held - what the stream is to have been sent, and how much of its sound and picture must have gone
  // first (never less than one fragment: the device must not meet it before any) - and taken by the
  // sender as soon as a delivery makes it due: nothing waits to be woken for it. Dropped once the
  // stream is told to play (restart_clock).
  struct FillerPlan {
    std::uint64_t bytes = 0;
    std::uint64_t after_sound = 0;    // frames
    std::uint64_t after_picture = 0;  // frames
  };
  void plan_filler(FillerPlan plan) FOC_EXCLUDES(mutex_);
  // The filler due now (once): how many bytes; none if not yet, or if the stream got there itself.
  [[nodiscard]] std::optional<std::uint64_t> take_due_filler() FOC_EXCLUDES(mutex_);
  void note_filler_sending() FOC_EXCLUDES(mutex_);
  // What the connection said of itself before and after the filler.
  struct FillerNet {
    std::optional<TcpSendInfo> before;
    std::optional<TcpSendInfo> after;
  };
  // Its last byte through to Windows; its bytes count as delivered once acknowledged, as any send's.
  void note_filler_delivered(std::uint64_t bytes, const FillerNet& net) FOC_EXCLUDES(mutex_);
  // The device has acknowledged all of the stream up to the filler's end, as the sender next saw.
  void note_filler_acknowledged() FOC_EXCLUDES(mutex_);
  // The filler sent: its size (0: none), what the stream had before it, when it began and was through.
  struct FillerReport {
    std::uint64_t bytes = 0;
    Delivered had;
    std::optional<std::chrono::steady_clock::time_point> began;
    std::optional<std::chrono::steady_clock::time_point> ended;
    std::optional<std::chrono::steady_clock::time_point> acknowledged;
    FillerNet net;
  };
  [[nodiscard]] FillerReport filler_report() const FOC_EXCLUDES(mutex_);
  // While a start is held (keep_with_picture, until restart_clock), every delivery sets `event`: its
  // owner looks again at once, rather than at its own coalesced pace. Set before a reader attaches.
  void wake_on_delivery(std::shared_ptr<const Event> event) noexcept { owner_wake_ = std::move(event); }
  // A start is held on what has been delivered (keep_with_picture, until restart_clock).
  [[nodiscard]] bool held_for_start() const noexcept {
    return held_for_start_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] Delivered delivered() const noexcept {
    return {.sound_frames = delivered_sound_.load(std::memory_order_relaxed),
            .picture_frames = delivered_picture_.load(std::memory_order_relaxed),
            .bytes = delivered_bytes_.load(std::memory_order_relaxed),
            .reach = delivered_reach_.load(std::memory_order_relaxed)};
  }
  // How far the device can play what it has acknowledged (core/timing/buffer_stages.h).
  [[nodiscard]] std::uint64_t frames_delivered() const noexcept {
    return delivered_reach_.load(std::memory_order_relaxed);
  }
  // Playing time of one paced send.
  [[nodiscard]] std::chrono::milliseconds batch_duration() const noexcept {
    return std::chrono::milliseconds((batch_frames_ * std::size_t{1000}) / format_.sample_rate);
  }
  // Changes how far ahead of real time the reader may get, on a live stream. A
  // deeper lead takes effect as fast as the producer supplies audio. Ignored for a
  // stream created without pacing (lead 0).
  void set_lead_frames(std::size_t frames) FOC_EXCLUDES(mutex_);

  // Delivery health, written by whoever sends the stream and read by its owner:
  // the longest time delivery to the device was held up since last asked.
  void note_delivery_delay(std::uint32_t delay_ms) noexcept {
    std::uint32_t seen = worst_delivery_delay_ms_.load(std::memory_order_relaxed);
    while ((seen == kNoDeliverySample || delay_ms > seen) &&
           !worst_delivery_delay_ms_.compare_exchange_weak(seen, delay_ms, std::memory_order_relaxed)) {
    }
  }
  // Empty when nothing was observed since last asked - which is not the same as a
  // delay of zero: a sender that spent the whole time waiting for a full device to
  // take more has measured nothing.
  [[nodiscard]] std::optional<std::uint32_t> take_worst_delivery_delay() noexcept {
    const std::uint32_t worst = worst_delivery_delay_ms_.exchange(kNoDeliverySample);
    return worst == kNoDeliverySample ? std::nullopt : std::optional<std::uint32_t>(worst);
  }

  // The connection's round trips since last asked (Windows' smoothed figure, read at each look):
  // their mean, and half the way from the shortest to the longest.
  struct RoundTrips {
    std::uint32_t mean_us = 0;
    std::uint32_t spread_us = 0;
  };
  void note_round_trip(std::uint32_t micros) noexcept {
    round_trip_sum_us_.fetch_add(micros, std::memory_order_relaxed);
    round_trip_count_.fetch_add(1, std::memory_order_relaxed);
    std::uint32_t seen = round_trip_least_us_.load(std::memory_order_relaxed);
    while (micros < seen &&
           !round_trip_least_us_.compare_exchange_weak(seen, micros, std::memory_order_relaxed)) {
    }
    seen = round_trip_most_us_.load(std::memory_order_relaxed);
    while (micros > seen &&
           !round_trip_most_us_.compare_exchange_weak(seen, micros, std::memory_order_relaxed)) {
    }
  }
  // Empty when none was read. (A reading noted while this takes them may count on either side.)
  [[nodiscard]] std::optional<RoundTrips> take_round_trips() noexcept {
    const std::uint32_t count = round_trip_count_.exchange(0, std::memory_order_relaxed);
    const std::uint64_t sum = round_trip_sum_us_.exchange(0, std::memory_order_relaxed);
    const std::uint32_t least = round_trip_least_us_.exchange(kNoDeliverySample, std::memory_order_relaxed);
    const std::uint32_t most = round_trip_most_us_.exchange(0, std::memory_order_relaxed);
    if (count == 0) {
      return std::nullopt;
    }
    return RoundTrips{.mean_us = static_cast<std::uint32_t>(sum / count),
                      .spread_us = most > least ? (most - least) / 2 : 0};
  }

  // For diagnostics, reset by reading: the longest a paced sleep overran (a busy or
  // throttled machine), and how often the reader found no audio to send (a slow
  // source or decoder upstream).
  struct SenderHealth {
    std::uint32_t max_late_wake_ms = 0;
    std::uint32_t waits_for_audio = 0;
  };
  [[nodiscard]] SenderHealth take_sender_health() noexcept {
    return {.max_late_wake_ms = max_late_wake_ms_.exchange(0),
            .waits_for_audio = waits_for_audio_.exchange(0)};
  }
  // Sends after a pause (stream_server.cpp: StreamTraceStats::note_window): how many, and before how
  // many of them the connection's congestion window had halved or less across it (to the least, from
  // the most).
  struct PauseWindows {
    std::uint32_t sends = 0;
    std::uint32_t shrunk = 0;
    std::uint32_t least_kb = 0;
    std::uint32_t from_kb = 0;
  };
  void note_pause_windows(PauseWindows windows) noexcept {
    pause_sends_.store(windows.sends, std::memory_order_relaxed);
    pause_shrunk_.store(windows.shrunk, std::memory_order_relaxed);
    pause_least_kb_.store(windows.least_kb, std::memory_order_relaxed);
    pause_from_kb_.store(windows.from_kb, std::memory_order_relaxed);
  }
  [[nodiscard]] PauseWindows pause_windows() const noexcept {
    return {.sends = pause_sends_.load(std::memory_order_relaxed),
            .shrunk = pause_shrunk_.load(std::memory_order_relaxed),
            .least_kb = pause_least_kb_.load(std::memory_order_relaxed),
            .from_kb = pause_from_kb_.load(std::memory_order_relaxed)};
  }
  // Size of one paced send, in bytes.
  [[nodiscard]] std::size_t batch_bytes() const noexcept { return batch_frames_ * format_.bytes_per_frame(); }

  // ---- consumer side

  // True once any reader has attached, i.e. the device has connected to fetch the
  // stream at least once.
  [[nodiscard]] bool has_had_reader() const FOC_EXCLUDES(mutex_);
  // Registers a new reader and returns its token; any previous reader is superseded.
  [[nodiscard]] std::uint64_t attach_reader() FOC_EXCLUDES(mutex_);
  // False once `reader_token` has been superseded or the stream aborted.
  [[nodiscard]] bool reader_active(std::uint64_t reader_token) const FOC_EXCLUDES(mutex_);
  // What a reader may send next, as a view into the stream's own buffer: no copy is
  // made. The audio is in `first` followed by `second` (the second piece is empty
  // unless the buffer wraps there); both hold whole frames. The view stays valid -
  // the producer cannot overwrite it - until the reader calls consume().
  struct View {
    ReadStatus status = ReadStatus::Timeout;
    std::span<const std::byte> first;
    std::span<const std::byte> second;
    [[nodiscard]] std::size_t bytes() const noexcept { return first.size() + second.size(); }
  };
  // Blocks up to `timeout` for audio the pacing allows, at most `max_bytes` of it.
  [[nodiscard]] View peek(std::uint64_t reader_token, std::size_t max_bytes,
                          std::chrono::milliseconds timeout) FOC_EXCLUDES(mutex_);
  // Releases the first `bytes` of what peek() showed: the reader is done with them.
  void consume(std::uint64_t reader_token, std::size_t bytes) FOC_EXCLUDES(mutex_);

  // peek(), a copy into `out`, and consume() in one call. Always whole frames.
  [[nodiscard]] ReadResult read(std::uint64_t reader_token, std::span<std::byte> out,
                                std::chrono::milliseconds timeout) FOC_EXCLUDES(mutex_);

 private:
  template <typename Sample>
  std::size_t write_samples(std::span<const Sample> interleaved, double gain) FOC_EXCLUDES(mutex_);
  [[nodiscard]] std::size_t paced_allowance_frames(Clock::time_point now) const FOC_REQUIRES(mutex_);
  // What keep_with_picture() lets go, `seconds` into the pacing clock (none: no limit).
  [[nodiscard]] std::size_t kept_allowance_frames(double seconds) const FOC_REQUIRES(mutex_);
  // Starts or stops the pacing clock as things now are: it runs while a reader is
  // attached and the device is neither paused nor stalled, and plays the stream.
  void run_clock(Clock::time_point now) FOC_REQUIRES(mutex_);
  // Of the picture behind the sound sent, what is made and waiting (see note_sent_ends), in
  // frames of the sound.
  [[nodiscard]] std::uint64_t picture_waiting() const FOC_REQUIRES(mutex_);
  [[nodiscard]] std::size_t buffered_bytes() const FOC_REQUIRES(mutex_) { return size_; }
  // Wakes a reader waiting on either state_changed_ or state_event_.
  void signal_state_change();
  // Sleeps for `duration` (a little longer is fine) or until the state changes.
  void sleep_paced(std::chrono::milliseconds duration);

  const PcmFormat format_;
  const std::size_t capacity_bytes_;
  std::size_t lead_frames_ FOC_GUARDED_BY(mutex_);
  // Frames released per send while pacing; 1 when pacing is off.
  const std::size_t batch_frames_;  // frames per paced send
  const bool extensible_header_;
  const bool flac_;
  const bool picture_bounds_buffering_;
  const sound::Shed shed_;  // as it began (its header: the blocks)
  const std::shared_ptr<video::VideoFrames> video_;
  std::atomic<std::uint32_t> shed_retunes_{0};  // (shed_retunes)
  std::atomic<std::uint32_t> max_late_wake_ms_{0};
  std::atomic<std::uint32_t> waits_for_audio_{0};
  static constexpr std::uint32_t kNoDeliverySample = 0xFFFFFFFF;
  std::atomic<std::uint32_t> worst_delivery_delay_ms_{kNoDeliverySample};
  std::atomic<std::uint64_t> round_trip_sum_us_{0};  // (take_round_trips)
  std::atomic<std::uint32_t> round_trip_count_{0};
  std::atomic<std::uint32_t> round_trip_least_us_{kNoDeliverySample};
  std::atomic<std::uint32_t> round_trip_most_us_{0};

  mutable Mutex mutex_;
  // Signalled when audio is written. A reader waits here only when it has nothing
  // to send.
  CondVar data_available_;
  // Signalled on finish/abort/pause/takeover only, never by the producer's steady
  // stream of writes. A reader held back by pacing sleeps on pace_timer_ and is
  // woken early through state_event_.
  CondVar state_changed_;
  Event state_event_{Event::Reset::Auto};
  CoalescingTimer pace_timer_;
  std::vector<std::byte> ring_ FOC_GUARDED_BY(mutex_);
  std::size_t head_ FOC_GUARDED_BY(mutex_) = 0;  // read position
  std::size_t size_ FOC_GUARDED_BY(mutex_) = 0;  // bytes buffered
  std::uint64_t frames_written_ FOC_GUARDED_BY(mutex_) = 0;
  std::uint64_t frames_read_ FOC_GUARDED_BY(mutex_) = 0;
  std::atomic<std::uint64_t> delivered_sound_{0};
  std::atomic<std::uint64_t> delivered_picture_{0};
  std::atomic<std::uint64_t> delivered_bytes_{0};
  std::atomic<std::uint64_t> delivered_reach_{0};
  std::optional<FillerPlan> filler_plan_ FOC_GUARDED_BY(mutex_);
  FillerReport filler_report_ FOC_GUARDED_BY(mutex_);
  std::atomic<bool> filler_planned_{false};  // filler_plan_ set: the sender's quick look
  std::atomic<std::uint32_t> pause_sends_{0};
  std::atomic<std::uint32_t> pause_shrunk_{0};
  std::atomic<std::uint32_t> pause_least_kb_{0};
  std::atomic<std::uint32_t> pause_from_kb_{0};
  std::atomic<bool> held_for_start_{false};  // keep_with_picture until restart_clock
  std::shared_ptr<const Event> owner_wake_;  // (wake_on_delivery)
  std::atomic<bool> bridging_{false};        // set_bridging
  std::atomic<bool> ended_{false};           // note_ended
  void wake_owner() const noexcept {
    if (owner_wake_ != nullptr &&
        (held_for_start_.load(std::memory_order_relaxed) || bridging_.load(std::memory_order_relaxed))) {
      owner_wake_->set();
    }
  }
  std::uint64_t reader_token_ FOC_GUARDED_BY(mutex_) = 0;
  sound::Shed shed_now_ FOC_GUARDED_BY(mutex_);  // (shed)
  bool finished_ FOC_GUARDED_BY(mutex_) = false;
  bool aborted_ FOC_GUARDED_BY(mutex_) = false;

  // Pacing: time accumulated while a reader was attached, not paused and not stalled.
  bool paused_ FOC_GUARDED_BY(mutex_) = false;
  bool stalled_ FOC_GUARDED_BY(mutex_) = false;
  bool waiting_to_play_ FOC_GUARDED_BY(mutex_) = false;
  bool kept_with_picture_ FOC_GUARDED_BY(mutex_) = false;
  // What the fragments sent carry (note_sent_ends); no picture end until one is told.
  std::uint64_t sent_sound_end_ FOC_GUARDED_BY(mutex_) = 0;
  std::optional<std::uint64_t> sent_picture_end_ FOC_GUARDED_BY(mutex_);
  FlacEncoder::Tally sound_tally_ FOC_GUARDED_BY(mutex_);
  bool pacing_suspended_ FOC_GUARDED_BY(mutex_) = false;
  bool clock_running_ FOC_GUARDED_BY(mutex_) = false;
  Clock::time_point clock_started_ FOC_GUARDED_BY(mutex_);
  Clock::duration clock_accumulated_ FOC_GUARDED_BY(mutex_){};
};

}  // namespace foc
