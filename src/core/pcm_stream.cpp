#include "pcm_stream.h"

#include "flac/encoder.h"
#include "timing/buffer_stages.h"
#include "video/stream/video_frames.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <concepts>
#include <iterator>
#include <string_view>
#include <thread>

namespace foc {
namespace {

constexpr unsigned kBitsPerByte = 8;
constexpr std::uint32_t kByteMask = 0xFF;

void put_le(std::vector<std::byte>& out, std::uint32_t value, unsigned byte_count) {
  for (unsigned index = 0; index < byte_count; ++index) {
    out.push_back(static_cast<std::byte>((value >> (index * kBitsPerByte)) & kByteMask));
  }
}

void put_tag(std::vector<std::byte>& out, std::string_view tag) {
  std::ranges::transform(tag, std::back_inserter(out), [](char ch) { return static_cast<std::byte>(ch); });
}

constexpr std::chrono::milliseconds kOneSecond{1000};

// Adding then subtracting 1.5 * 2^52 rounds a double to the nearest integer, ties to
// even - what std::lrint does in the default rounding mode - for any |x| < 2^51.
// Unlike std::lrint (a library call here) it is plain arithmetic, which the compiler
// can vectorise.
constexpr double kRoundToInteger = 6755399441055744.0;
// The trick needs double arithmetic carried out in double precision (true with
// SSE2 and on ARM64; not with x87 extended precision).
static_assert(FLT_EVAL_METHOD == 0, "kRoundToInteger rounding requires strict double evaluation");

// Converts `samples` to little-endian integers of `Bytes` bytes each at `out`, which
// must have room for samples.size() * Bytes bytes. Branch-free so that it vectorises:
// this loop is the plugin's entire per-sample cost.
template <unsigned Bytes, std::floating_point Sample>
void convert_block(std::span<const Sample> samples, std::byte* FOC_RESTRICT out, double scale,
                   double full_scale) {
  const double low = -full_scale;
  const double high = full_scale - 1.0;
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): the caller sized
  // `out`; indexing through a hardened span would put a check on every byte.
  for (const Sample sample : samples) {
    const double product = static_cast<double>(sample) * scale;
    const double finite = std::isnan(product) ? 0.0 : product;  // NaN becomes silence
    const double clipped = std::min(std::max(finite, low), high);
    const auto value =
        static_cast<std::uint32_t>(static_cast<std::int32_t>((clipped + kRoundToInteger) - kRoundToInteger));
    for (unsigned index = 0; index < Bytes; ++index) {
      out[index] = static_cast<std::byte>((value >> (index * kBitsPerByte)) & kByteMask);
    }
    out += Bytes;
  }
  // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

template <std::floating_point Sample>
void convert_samples(std::span<const Sample> samples, unsigned bits_per_sample, std::vector<std::byte>& out,
                     double gain) {
  const unsigned bytes_per_sample = bits_per_sample / kBitsPerByte;
  const double full_scale = std::ldexp(1.0, static_cast<int>(bits_per_sample) - 1);
  // Volume and scaling to integer range are one multiplication.
  const double scale = full_scale * gain;
  const std::size_t offset = out.size();
  out.resize(offset + (samples.size() * bytes_per_sample));
  std::byte* const target = std::span(out).subspan(offset).data();
  switch (bytes_per_sample) {
    case 2:
      convert_block<2>(samples, target, scale, full_scale);
      break;
    case 3:
      convert_block<3>(samples, target, scale, full_scale);
      break;
    case 4:
      convert_block<4>(samples, target, scale, full_scale);
      break;
    default:
      convert_block<1>(samples, target, scale, full_scale);
      break;
  }
}

// Into memory the caller provides: exactly samples.size() * bits_per_sample / 8 bytes.
template <std::floating_point Sample>
void convert_float_to_pcm_into(std::span<const Sample> samples, unsigned bits_per_sample,
                               std::span<std::byte> out, double gain) {
  const unsigned bytes_per_sample = bits_per_sample / kBitsPerByte;
  const double full_scale = std::ldexp(1.0, static_cast<int>(bits_per_sample) - 1);
  const double scale = full_scale * gain;
  if (out.size() < samples.size() * bytes_per_sample) {
    return;  // never, by the callers' arithmetic; nothing is written past the end
  }
  switch (bytes_per_sample) {
    case 2:
      convert_block<2>(samples, out.data(), scale, full_scale);
      break;
    case 3:
      convert_block<3>(samples, out.data(), scale, full_scale);
      break;
    case 4:
      convert_block<4>(samples, out.data(), scale, full_scale);
      break;
    default:
      convert_block<1>(samples, out.data(), scale, full_scale);
      break;
  }
}

}  // namespace

FlacEncoder::Format flac_format(const PcmFormat& format, sound::Shed shed) noexcept {
  return {.sample_rate = format.sample_rate,
          .channels = format.channels,
          .bits_per_sample = format.bits_per_sample,
          .short_blocks = shed.on() && !shed.variable_blocks,
          .variable_blocks = shed.variable_blocks,
          .keep_bits = shed.keep_bits,
          .shed_level = shed.level,
          .shed_every = shed.shed_every,
          .shed_tuning = shed.tuning,
          .first_sample = shed.first_sample,
          .step_every = shed.step_every};
}

std::vector<std::byte> make_wav_header(const PcmFormat& format, bool extensible) {
  // A live stream has no known length. The maximal sizes tell the receiver to keep
  // reading until the connection closes.
  constexpr std::uint32_t kUnknownSize = 0xFFFFFFFF;
  constexpr std::uint32_t kFmtChunkSize = 16;
  constexpr std::uint32_t kFmtChunkSizeExtensible = 40;
  constexpr std::uint32_t kFormatTagPcm = 1;
  constexpr std::uint32_t kFormatTagExtensible = 0xFFFE;
  constexpr std::uint32_t kExtensionSize = 22;
  constexpr std::uint32_t kFrontLeftRight = 0x3;
  constexpr std::size_t kHeaderSize = 68;
  // KSDATAFORMAT_SUBTYPE_PCM, as stored in the file.
  constexpr std::array<std::uint8_t, 16> kSubFormatPcm{0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                                                       0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};

  const auto block_align = static_cast<std::uint32_t>(format.bytes_per_frame());
  std::vector<std::byte> out;
  out.reserve(kHeaderSize);
  put_tag(out, "RIFF");
  put_le(out, kUnknownSize, 4);
  put_tag(out, "WAVE");
  put_tag(out, "fmt ");
  put_le(out, extensible ? kFmtChunkSizeExtensible : kFmtChunkSize, 4);
  put_le(out, extensible ? kFormatTagExtensible : kFormatTagPcm, 2);
  put_le(out, format.channels, 2);
  put_le(out, format.sample_rate, 4);
  put_le(out, format.sample_rate * block_align, 4);
  put_le(out, block_align, 2);
  put_le(out, format.bits_per_sample, 2);
  if (extensible) {
    put_le(out, kExtensionSize, 2);
    put_le(out, format.bits_per_sample, 2);  // valid bits
    put_le(out, format.channels == 2 ? kFrontLeftRight : 0, 4);
    std::ranges::transform(kSubFormatPcm, std::back_inserter(out),
                           [](std::uint8_t byte) { return std::byte{byte}; });
  }
  put_tag(out, "data");
  put_le(out, kUnknownSize, 4);
  return out;
}

void convert_float_to_pcm(std::span<const float> samples, unsigned bits_per_sample,
                          std::vector<std::byte>& out, double gain) {
  convert_samples(samples, bits_per_sample, out, gain);
}

void convert_float_to_pcm(std::span<const double> samples, unsigned bits_per_sample,
                          std::vector<std::byte>& out, double gain) {
  convert_samples(samples, bits_per_sample, out, gain);
}

PcmStream::PcmStream(const PcmFormat& format, const Options& options,
                     std::shared_ptr<video::VideoFrames> video)
    : format_(format),
      capacity_bytes_(std::max<std::size_t>(options.capacity_frames, 1) * format.bytes_per_frame()),
      lead_frames_(options.lead_frames),
      batch_frames_(
          options.lead_frames == 0
              ? 1
              : std::max<std::size_t>(1, (static_cast<std::size_t>(format.sample_rate) *
                                          static_cast<std::size_t>(std::max<std::chrono::milliseconds::rep>(
                                              options.send_interval.count(), 1))) /
                                             static_cast<std::size_t>(kOneSecond.count()))),
      extensible_header_(options.extensible_header),
      flac_(options.flac),
      picture_bounds_buffering_(options.picture_bounds_buffering),
      shed_(options.shed),
      video_(std::move(video)),
      ring_(capacity_bytes_),
      shed_now_(options.shed) {}

sound::Shed PcmStream::shed() const {
  const MutexLock lock(mutex_);
  return shed_now_;
}

void PcmStream::retune_shed(std::uint8_t level, sound::ShedTuning tuning) {
  {
    const MutexLock lock(mutex_);
    shed_now_.level = level;
    shed_now_.tuning = tuning;
  }
  shed_retunes_.fetch_add(1, std::memory_order_release);
}

std::vector<std::byte> PcmStream::header() const {
  if (flac_) {
    return FlacEncoder(flac_format(format_, shed_)).stream_header();
  }
  return make_wav_header(format_, extensible_header_);
}

std::size_t PcmStream::writable_frames() const {
  const MutexLock lock(mutex_);
  if (finished_ || aborted_) {
    return 0;
  }
  return (capacity_bytes_ - size_) / format_.bytes_per_frame();
}

std::size_t PcmStream::write(std::span<const float> interleaved, double gain) {
  return write_samples(interleaved, gain);
}

std::size_t PcmStream::write(std::span<const double> interleaved, double gain) {
  return write_samples(interleaved, gain);
}

template <typename Sample>
std::size_t PcmStream::write_samples(std::span<const Sample> interleaved, double gain) {
  const std::size_t frame_bytes = format_.bytes_per_frame();
  const MutexLock lock(mutex_);
  if (finished_ || aborted_) {
    return 0;
  }
  const std::size_t offered = interleaved.size() / format_.channels;
  const std::size_t frames = std::min(offered, (capacity_bytes_ - size_) / frame_bytes);
  if (frames == 0) {
    return 0;
  }

  // Converted straight into the ring: up to its end, then on from its start.
  const std::size_t sample_bytes = format_.bits_per_sample / kBitsPerByte;
  const std::size_t total_bytes = frames * frame_bytes;
  const std::span<std::byte> ring(ring_);
  const std::size_t tail = (head_ + size_) % capacity_bytes_;
  const std::size_t first_bytes = std::min(total_bytes, capacity_bytes_ - tail);
  const std::span<const Sample> source = interleaved.first(frames * format_.channels);
  const std::span<const Sample> before_wrap = source.first(first_bytes / sample_bytes);
  convert_float_to_pcm_into(before_wrap, format_.bits_per_sample, ring.subspan(tail, first_bytes), gain);
  convert_float_to_pcm_into(source.subspan(before_wrap.size()), format_.bits_per_sample,
                            ring.first(total_bytes - first_bytes), gain);

  size_ += total_bytes;
  frames_written_ += frames;
  data_available_.notify_all();
  return frames;
}

void PcmStream::finish() {
  const MutexLock lock(mutex_);
  finished_ = true;
  data_available_.notify_all();
  signal_state_change();
}

void PcmStream::finish_at_once() {
  const MutexLock lock(mutex_);
  finished_ = true;
  pacing_suspended_ = true;
  data_available_.notify_all();
  signal_state_change();
}

void PcmStream::abort() {
  const MutexLock lock(mutex_);
  aborted_ = true;
  size_ = 0;
  data_available_.notify_all();
  signal_state_change();
}

void PcmStream::set_paused(bool paused) {
  const MutexLock lock(mutex_);
  if (paused_ == paused) {
    return;
  }
  paused_ = paused;
  run_clock(Clock::now());
  data_available_.notify_all();
  signal_state_change();
}

void PcmStream::set_stalled(bool stalled) {
  const MutexLock lock(mutex_);
  if (stalled_ == stalled) {
    return;
  }
  stalled_ = stalled;
  run_clock(Clock::now());
  signal_state_change();
}

void PcmStream::restart_clock() {
  const MutexLock lock(mutex_);
  const Clock::time_point now = Clock::now();
  waiting_to_play_ = false;
  kept_with_picture_ = false;
  held_for_start_.store(false, std::memory_order_relaxed);
  filler_plan_.reset();
  filler_planned_.store(false, std::memory_order_relaxed);
  clock_accumulated_ = {};
  clock_started_ = now;
  run_clock(now);  // (a clock that waited starts)
  signal_state_change();
}

void PcmStream::wait_to_play() {
  const MutexLock lock(mutex_);
  waiting_to_play_ = true;
  run_clock(Clock::now());
}

void PcmStream::keep_with_picture() {
  const MutexLock lock(mutex_);
  kept_with_picture_ = true;
  held_for_start_.store(true, std::memory_order_relaxed);
}

void PcmStream::plan_filler(FillerPlan plan) {
  const MutexLock lock(mutex_);
  filler_plan_ = plan;
  filler_report_ = {};
  filler_planned_.store(true, std::memory_order_relaxed);
}

std::optional<std::uint64_t> PcmStream::take_due_filler() {
  if (!filler_planned_.load(std::memory_order_relaxed)) {
    return std::nullopt;
  }
  const MutexLock lock(mutex_);
  if (!filler_plan_) {
    return std::nullopt;
  }
  const Delivered had = delivered();
  if (had.sound_frames < filler_plan_->after_sound ||
      had.picture_frames < std::max<std::uint64_t>(filler_plan_->after_picture, 1)) {
    return std::nullopt;
  }
  const std::uint64_t wanted = filler_plan_->bytes;
  filler_plan_.reset();
  filler_planned_.store(false, std::memory_order_relaxed);
  if (had.bytes >= wanted) {
    return std::nullopt;
  }
  filler_report_.had = had;
  return wanted - had.bytes;
}

void PcmStream::note_filler_sending() {
  const MutexLock lock(mutex_);
  filler_report_.began = Clock::now();
}

void PcmStream::note_filler_acknowledged() {
  const MutexLock lock(mutex_);
  filler_report_.acknowledged = Clock::now();
}

void PcmStream::note_filler_delivered(std::uint64_t bytes, const FillerNet& net) {
  {
    const MutexLock lock(mutex_);
    filler_report_.bytes = bytes;
    filler_report_.ended = Clock::now();
    filler_report_.net = net;
  }
}

PcmStream::FillerReport PcmStream::filler_report() const {
  const MutexLock lock(mutex_);
  return filler_report_;
}

bool PcmStream::waiting_to_play() const {
  const MutexLock lock(mutex_);
  return waiting_to_play_;
}

void PcmStream::note_sound(const FlacEncoder::Tally& tally) {
  const MutexLock lock(mutex_);
  sound_tally_ = tally;
}

FlacEncoder::Tally PcmStream::sound_tally() const {
  const MutexLock lock(mutex_);
  return sound_tally_;
}

void PcmStream::note_sent_ends(std::uint64_t sound, std::uint64_t picture) {
  const MutexLock lock(mutex_);
  sent_sound_end_ = sound;
  sent_picture_end_ = picture;
}

std::uint64_t PcmStream::picture_waiting() const {
  if (video_ == nullptr || !sent_picture_end_ || *sent_picture_end_ >= sent_sound_end_ ||
      video_->frames_per_second() == 0) {
    return 0;
  }
  // Made (or held) through frame n: through n / rate seconds of the sound.
  const std::uint64_t made = (video_->decided_through() * format_.sample_rate) / video_->frames_per_second();
  const std::uint64_t ready = std::min(made, sent_sound_end_);
  const std::uint64_t most =
      std::uint64_t{format_.sample_rate} * static_cast<std::uint64_t>(kMostPictureCredit.count());
  return ready > *sent_picture_end_ ? std::min(ready - *sent_picture_end_, most) : 0;
}

void PcmStream::run_clock(Clock::time_point now) {
  const bool run = reader_token_ != 0 && !paused_ && !stalled_ && !waiting_to_play_;
  if (run == clock_running_) {
    return;
  }
  if (run) {
    clock_started_ = now;
  } else {
    clock_accumulated_ += now - clock_started_;
  }
  clock_running_ = run;
}

bool PcmStream::set_pacing(bool enabled) {
  const MutexLock lock(mutex_);
  if (pacing_suspended_ != enabled) {
    return false;  // already in the requested state
  }
  pacing_suspended_ = !enabled;
  // A reader sleeping until its next batch must re-evaluate now.
  signal_state_change();
  return true;
}

std::uint64_t PcmStream::frames_written() const {
  const MutexLock lock(mutex_);
  return frames_written_;
}

std::uint64_t PcmStream::frames_read() const {
  const MutexLock lock(mutex_);
  return frames_read_;
}

std::uint64_t PcmStream::frames_sent() const {
  const MutexLock lock(mutex_);
  if (video_ == nullptr) {
    return frames_read_;
  }
  return buffer_stages::reach({.sound = sent_sound_end_, .with_picture = true, .picture = sent_picture_end_});
}

bool PcmStream::has_had_reader() const {
  const MutexLock lock(mutex_);
  return reader_token_ != 0;
}

std::uint64_t PcmStream::attach_reader() {
  const MutexLock lock(mutex_);
  ++reader_token_;
  run_clock(Clock::now());
  // Wake a superseded reader, wherever it is waiting.
  data_available_.notify_all();
  signal_state_change();
  return reader_token_;
}

bool PcmStream::reader_active(std::uint64_t reader_token) const {
  const MutexLock lock(mutex_);
  return !aborted_ && reader_token == reader_token_;
}

std::size_t PcmStream::paced_allowance_frames(Clock::time_point now) const {
  if (lead_frames_ == 0) {
    return SIZE_MAX;
  }
  Clock::duration elapsed = clock_accumulated_;
  if (clock_running_) {
    elapsed += now - clock_started_;
  }
  const double seconds = std::chrono::duration<double>(elapsed).count();
  const std::size_t kept = kept_allowance_frames(seconds);
  if (pacing_suspended_) {
    return kept;
  }
  const double budget =
      static_cast<double>(lead_frames_) + (seconds * static_cast<double>(format_.sample_rate));
  // What the device can play of it: its sound, less the picture waiting to go with it.
  const std::uint64_t playable = frames_read_ - std::min(picture_waiting(), frames_read_);
  const double remaining = budget - static_cast<double>(playable);
  return std::min(kept, remaining <= 0.0 ? 0 : static_cast<std::size_t>(remaining));
}

std::size_t PcmStream::kept_allowance_frames(double seconds) const {
  const bool bounded = kept_with_picture_ || (pacing_suspended_ && picture_bounds_buffering_);
  if (!bounded || video_ == nullptr || video_->frames_per_second() == 0) {
    return SIZE_MAX;
  }
  // Made (or held) through frame n: through n / rate seconds of the sound - and a fragment past
  // it, so that what is made goes out with the next fragment, not behind the sound to come.
  const std::uint64_t made = (video_->decided_through() * format_.sample_rate) / video_->frames_per_second();
  const std::uint64_t past =
      std::uint64_t{format_.sample_rate} * static_cast<std::uint64_t>(kKeptPast.count());
  const auto real_time = static_cast<std::uint64_t>(seconds * static_cast<double>(format_.sample_rate));
  const std::uint64_t most = std::max(made + past, real_time);
  return most > frames_read_ ? static_cast<std::size_t>(most - frames_read_) : 0;
}

PcmStream::View PcmStream::peek(std::uint64_t reader_token, std::size_t max_bytes,
                                std::chrono::milliseconds timeout) {
  const std::size_t frame_bytes = format_.bytes_per_frame();
  const Clock::time_point deadline = Clock::now() + timeout;
  while (true) {
    std::chrono::milliseconds pace{0};
    {
      MutexLock lock(mutex_);
      if (aborted_) {
        return {.status = ReadStatus::Aborted, .first = {}, .second = {}};
      }
      if (reader_token != reader_token_) {
        return {.status = ReadStatus::Superseded, .first = {}, .second = {}};
      }

      const Clock::time_point now = Clock::now();
      const std::size_t buffered_frames = buffered_bytes() / frame_bytes;
      const std::size_t allowance = paced_allowance_frames(now);
      const std::size_t room = max_bytes / frame_bytes;
      const std::size_t frames = std::min({buffered_frames, allowance, room});
      // When pacing (not data) is the limit, hold back until a whole batch may go:
      // many small sends cost far more than a few larger ones. When data is the limit
      // (start of a stream, its tail) send what there is without delay.
      const std::size_t batch = std::min(batch_frames_, room);
      const bool pacing_limited = allowance < buffered_frames;
      if (frames > 0 && (!pacing_limited || frames >= batch)) {
        // Nothing is copied or released here. The producer only ever writes into
        // free space, and this stretch stays counted as occupied until consume().
        const std::size_t bytes = frames * frame_bytes;
        const std::span<const std::byte> ring(ring_);
        const std::size_t first = std::min(bytes, capacity_bytes_ - head_);
        return {.status = ReadStatus::Data,
                .first = ring.subspan(head_, first),
                .second = ring.first(bytes - first)};
      }

      if (buffered_frames == 0 && finished_) {
        return {.status = ReadStatus::End, .first = {}, .second = {}};
      }
      if (now >= deadline) {
        return {.status = ReadStatus::Timeout, .first = {}, .second = {}};
      }
      if (pacing_limited) {
        // Sleep until the allowance has grown to a batch. Nothing signals that, and
        // the producer's writes must not cut the sleep short, so it is a timed sleep
        // (taken below, without the lock). While paused the allowance does not grow;
        // the deadline bounds the wait.
        const auto missing = static_cast<std::chrono::milliseconds::rep>(batch - std::min(batch, frames));
        const std::chrono::milliseconds needed{((missing * kOneSecond.count()) / format_.sample_rate) + 1};
        const auto until_deadline = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        pace = std::max(std::min(needed, until_deadline), std::chrono::milliseconds{1});
      } else {
        waits_for_audio_.fetch_add(1, std::memory_order_relaxed);
        (void)data_available_.wait_until(lock, deadline);
      }
    }
    if (pace.count() > 0) {
      sleep_paced(pace);
    }
  }
}

void PcmStream::consume(std::uint64_t reader_token, std::size_t bytes) {
  const MutexLock lock(mutex_);
  // A reader that has been replaced, or a stream that was aborted (and emptied)
  // meanwhile, has nothing left to release.
  if (reader_token != reader_token_ || aborted_) {
    return;
  }
  const std::size_t released = std::min(bytes, size_);
  head_ = (head_ + released) % capacity_bytes_;
  size_ -= released;
  frames_read_ += released / format_.bytes_per_frame();
}

PcmStream::ReadResult PcmStream::read(std::uint64_t reader_token, std::span<std::byte> out,
                                      std::chrono::milliseconds timeout) {
  const View view = peek(reader_token, out.size(), timeout);
  if (view.status != ReadStatus::Data) {
    return {.status = view.status, .count = 0};
  }
  std::ranges::copy(view.first, out.begin());
  std::ranges::copy(view.second, out.subspan(view.first.size()).begin());
  consume(reader_token, view.bytes());
  return {.status = ReadStatus::Data, .count = view.bytes()};
}

void PcmStream::set_lead_frames(std::size_t frames) {
  const MutexLock lock(mutex_);
  if (lead_frames_ == 0 || frames == 0 || frames == lead_frames_) {
    return;
  }
  lead_frames_ = frames;
  signal_state_change();  // a deeper lead may allow a send right now
}

void PcmStream::signal_state_change() {
  state_changed_.notify_all();
  state_event_.set();
}

void PcmStream::sleep_paced(std::chrono::milliseconds duration) {
  // Late is harmless: the allowance follows the clock, so nothing accumulates, and
  // the device holds seconds of audio. Letting Windows choose the moment within a
  // fifth of the sleep lets it merge this wakeup with others.
  constexpr std::chrono::milliseconds::rep kToleranceDivisor = 5;
  constexpr std::chrono::milliseconds kMaxTolerance{100};
  constexpr std::chrono::milliseconds kBackstop{250};
  // A held start is the exception: it waits for nothing it need not.
  const std::chrono::milliseconds tolerance = held_for_start_.load(std::memory_order_relaxed)
                                                  ? std::chrono::milliseconds{0}
                                                  : std::min(duration / kToleranceDivisor, kMaxTolerance);
  const Clock::time_point began = Clock::now();
  bool woken_early = false;
  if (state_event_.valid() && pace_timer_.arm(duration, tolerance)) {
    const std::array<HANDLE, 2> handles{state_event_.get(), pace_timer_.get()};
    woken_early = WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE,
                                         static_cast<DWORD>((duration + tolerance + kBackstop).count())) ==
                  WAIT_OBJECT_0;
  } else {
    std::this_thread::sleep_for(duration);
  }
  if (!woken_early) {
    // Beyond what was asked plus the slack we allowed: the machine was busy.
    const auto late =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began) - duration - tolerance;
    const auto late_ms =
        static_cast<std::uint32_t>(std::max<std::chrono::milliseconds::rep>(late.count(), 0));
    std::uint32_t seen = max_late_wake_ms_.load(std::memory_order_relaxed);
    while (late_ms > seen &&
           !max_late_wake_ms_.compare_exchange_weak(seen, late_ms, std::memory_order_relaxed)) {
    }
  }
}

}  // namespace foc
