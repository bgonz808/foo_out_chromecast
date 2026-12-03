// The audio a hosted visualiser is shown: a window of the most recent sound, kept by
// its time in the stream, from which any stretch can be read back - as samples, or
// as a spectrum.
//
// A visualiser asks its host "what time is it?" and then for the sound around that
// time. When the picture is drawn ahead of the music, both answers are ours: the
// time is the frame being drawn, and the sound is what we have buffered for it. This
// is that buffer. Sound is appended as it is produced; what is older than the window
// is forgotten; a stretch that is not (or not yet) held reads as silence.
//
// Memory is fixed when it is made, and appending allocates nothing. Not locked: the
// thread that appends and the thread that reads must take turns by their own means.
#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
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
  // Keeps the last `seconds` of sound with this many channels at this rate.
  AudioWindow(std::uint32_t sample_rate, std::uint32_t channels, double seconds);

  [[nodiscard]] std::uint32_t sample_rate() const noexcept { return sample_rate_; }
  [[nodiscard]] std::uint32_t channels() const noexcept { return channels_; }
  // The stretch held, in seconds from the start of the stream: [start, end).
  [[nodiscard]] double start() const noexcept;
  [[nodiscard]] double end() const noexcept;

  // Appends sound (samples of all channels in turn), continuing where the last
  // append ended. A trailing part-frame is ignored.
  void append(std::span<const float> interleaved) noexcept;
  // Forgets everything; the next append is taken to start at `time`.
  void restart(double time) noexcept;

  // `frames` frames starting at `time`, into `out`: all channels in turn, or one
  // channel that is their average if `mono`. Silence wherever nothing is held.
  void read(double time, std::size_t frames, bool mono, std::vector<float>& out) const;

  // The spectrum of the `size` frames centred on `time`: size / 2 magnitudes for
  // each channel in turn (or for their average if `mono`), bin by bin. `size` is
  // rounded down to a power of two, at least 2.
  void spectrum(double time, std::size_t size, bool mono, std::vector<float>& out,
                SpectrumScratch& scratch) const;

 private:
  [[nodiscard]] float sample(std::int64_t frame, std::uint32_t channel) const noexcept;

  std::uint32_t sample_rate_;
  std::uint32_t channels_;
  std::size_t capacity_;          // frames the window holds
  std::vector<float> samples_;    // a ring: capacity_ frames
  std::int64_t first_frame_ = 0;  // the stream position of the oldest frame held
  std::size_t frames_ = 0;        // frames held
};

}  // namespace foc::video
