// The audio a hosted visualiser is shown: a window of the most recent sound, kept by
// its time in the stream, from which any stretch can be read back - as samples, or
// as a spectrum.
//
// A visualiser asks its host "what time is it?" and then for the sound around that
// time. When the picture is drawn ahead of the music, both answers are ours: the
// time is the frame being drawn, and the sound is what we have buffered for it. This
// is that buffer. Sound is appended as it is produced; a stretch that is not (or not
// yet, or no longer) held reads as silence.
//
// What is kept is what is wanted: the owner says from when on sound may still be read
// (keep_from - the picture's next frame, less how far back its visualizer reads), and
// only sound before that is let go. Its room comes in pages that are used again: one
// is had (allocated) only when what is wanted outgrows the pages there are, and pages
// unused through a calm are let go - so room follows what the picture needs (about a
// second when it keeps up; the seconds of a start's rush while it catches up), not a
// fixed stretch. At most `most_bytes` are had: there the oldest sound is written over
// even while wanted, and the window counts it (lost) so that the owner can give up
// the frames that wanted it.
//
// Not locked: the thread that appends and the thread that reads must take turns by
// their own means.
#pragma once

#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace foc::video {

// Working memory for spectrum(), kept by the caller so that it is reused: sized by the
// first spectrum asked of it, it allocates nothing for the next of that size.
struct SpectrumScratch {
  std::vector<std::complex<double>> values;
  std::vector<float> samples;     // one channel's stretch
  std::vector<float> magnitudes;  // its spectrum
};

// The magnitudes of the lower half of a spectrum of `samples` (one channel; its
// length a power of two), into `bins` (half as many). A raised-cosine window is
// applied, and the scale is such that a full-scale sine reads about 1 in its bin.
void magnitude_spectrum(std::span<const float> samples, std::span<float> bins, SpectrumScratch& scratch);

class AudioWindow {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr std::size_t kMostBytes = std::size_t{16} << 20U;
  static constexpr std::size_t kPageBytes = std::size_t{64} << 10U;
  struct Limits {
    std::size_t most_bytes = kMostBytes;              // room had at most, held and spare
    std::size_t page_bytes = kPageBytes;              // room is had and let go a page at a time
    Clock::duration calm = std::chrono::seconds(10);  // pages beyond what was wanted through it go
  };
  struct Figures {
    std::size_t page_bytes = 0;   // a page, as made (whole frames)
    std::size_t pages = 0;        // had now: holding sound, or spare
    std::size_t most_pages = 0;   // the most had at once
    std::size_t limit_pages = 0;  // the most there may be
    std::uint64_t grown = 0;      // pages had (allocations)
    std::uint64_t let_go = 0;     // pages let go after a calm
    std::uint64_t refused = 0;    // pages that could not be had (no memory)
    std::uint64_t lost = 0;       // frames of sound written over while still wanted
    double lost_until = 0.0;      // and where the newest of them ended, in seconds
  };

  // Sound with this many channels at this rate; room within `limits`. Nothing held yet.
  AudioWindow(std::uint32_t sample_rate, std::uint32_t channels, Limits limits);

  [[nodiscard]] std::uint32_t sample_rate() const noexcept { return sample_rate_; }
  [[nodiscard]] std::uint32_t channels() const noexcept { return channels_; }
  // The stretch held, in seconds from the start of the stream: [start, end).
  [[nodiscard]] double start() const noexcept;
  [[nodiscard]] double end() const noexcept;

  // Appends sound (samples of all channels in turn), continuing where the last
  // append ended. A trailing part-frame is ignored. Has a page only when no unwanted
  // one can be used again; at the most, writes over the oldest (see Figures::lost).
  void append(std::span<const float> interleaved) noexcept;
  // Forgets everything; the next append is taken to start at `time`. Everything is
  // wanted again until keep_from() says otherwise; the pages stay, spare.
  void restart(double time) noexcept;
  // Sound before `time` will not be read again: its room may be used for new sound.
  void keep_from(double time) noexcept;
  // At `now`: once a calm has passed, pages beyond half again the most that were wanted
  // through it are let go.
  void tend(Clock::time_point now) noexcept;
  [[nodiscard]] Figures figures() const noexcept;

  // `frames` frames starting at `time`, into `out`: all channels in turn, or one
  // channel that is their average if `mono`. Silence wherever nothing is held.
  void read(double time, std::size_t frames, bool mono, std::vector<float>& out) const;

  // The spectrum of the `size` frames centred on `time`: size / 2 magnitudes for
  // each channel in turn (or for their average if `mono`), bin by bin. `size` is
  // rounded down to a power of two, at least 2.
  void spectrum(double time, std::size_t size, bool mono, std::vector<float>& out,
                SpectrumScratch& scratch) const;

 private:
  static constexpr std::int64_t kAllWanted = std::numeric_limits<std::int64_t>::min();

  [[nodiscard]] float sample(std::int64_t frame, std::uint32_t channel) const noexcept;
  // The page a frame of the stream is in, and where that page's room is.
  [[nodiscard]] std::int64_t page_of(std::int64_t frame) const noexcept;
  [[nodiscard]] std::size_t slot_of(std::int64_t page) const noexcept;
  // Pages holding sound, and those holding sound still wanted.
  [[nodiscard]] std::size_t held_pages() const noexcept;
  [[nodiscard]] std::size_t wanted_pages() const noexcept;
  // Room for `page`, the head about to enter it: unwanted pages used again first.
  // False if none could be had at all.
  [[nodiscard]] bool room_for(std::int64_t page) noexcept;
  // The oldest page's sound is let go and its room becomes spare.
  void release_oldest() noexcept;

  std::uint32_t sample_rate_;
  std::uint32_t channels_;
  Limits limits_;
  std::size_t page_frames_;                // frames a page holds
  std::vector<std::vector<float>> slots_;  // page p's room is slots_[p mod size]; empty if none
  std::vector<std::vector<float>> spare_;  // room had and holding nothing: the first spare_count_
  std::size_t spare_count_ = 0;
  std::int64_t first_frame_ = 0;             // the stream position of the oldest frame held
  std::size_t frames_ = 0;                   // frames held
  std::int64_t wanted_from_ = kAllWanted;    // frames before it are not wanted (keep_from)
  std::size_t had_ = 0;                      // pages had: in slots_ and spare_
  std::size_t most_wanted_ = 0;              // pages wanted at most since the last look
  Clock::time_point looked_ = Clock::now();  // (tend)
  Figures figures_;
};

}  // namespace foc::video
