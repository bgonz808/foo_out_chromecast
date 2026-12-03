#include "audio_window.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

namespace foc::video {
namespace {

// The largest power of two that is at most `value`, and at least 2.
std::size_t power_of_two_at_most(std::size_t value) noexcept {
  std::size_t result = 2;
  while (result * 2 <= value) {
    result *= 2;
  }
  return result;
}

// Reorders `values` so that each sits at the position whose number is its own with
// the bits reversed: the first step of the transform below.
void reverse_bit_order(std::span<std::complex<double>> values) noexcept {
  const std::size_t count = values.size();
  std::size_t reversed = 0;
  for (std::size_t index = 1; index < count; ++index) {
    std::size_t bit = count / 2;
    while ((reversed & bit) != 0) {
      reversed ^= bit;
      bit /= 2;
    }
    reversed ^= bit;
    if (index < reversed) {
      std::swap(values[index], values[reversed]);
    }
  }
}

// The discrete Fourier transform of `values`, in place; their number is a power of two.
void transform(std::span<std::complex<double>> values) noexcept {
  const std::size_t count = values.size();
  reverse_bit_order(values);
  for (std::size_t length = 2; length <= count; length *= 2) {
    const std::complex<double> step =
        std::polar(1.0, (-2.0 * std::numbers::pi) / static_cast<double>(length));
    for (std::size_t start = 0; start < count; start += length) {
      std::complex<double> twist = 1.0;
      for (std::size_t index = 0; index < length / 2; ++index) {
        const std::complex<double> even = values[start + index];
        const std::complex<double> odd = values[start + index + (length / 2)] * twist;
        values[start + index] = even + odd;
        values[start + index + (length / 2)] = even - odd;
        twist *= step;
      }
    }
  }
}

// Where a frame of the stream sits in a ring of `capacity` frames.
std::size_t slot_of(std::int64_t frame, std::size_t capacity) noexcept {
  const auto size = static_cast<std::int64_t>(capacity);
  return static_cast<std::size_t>(((frame % size) + size) % size);
}

}  // namespace

void magnitude_spectrum(std::span<const float> samples, std::span<float> bins, SpectrumScratch& scratch) {
  // A raised cosine halves a sine's reading, and a sine's energy is split between
  // the two halves of the spectrum: so times four, over the number of samples.
  constexpr double kHalf = 0.5;
  constexpr double kScale = 4.0;
  const std::size_t count = samples.size();
  scratch.values.resize(count);
  for (std::size_t index = 0; index < count; ++index) {
    const double window = kHalf - (kHalf * std::cos((2.0 * std::numbers::pi * static_cast<double>(index)) /
                                                    static_cast<double>(count)));
    scratch.values[index] = static_cast<double>(samples[index]) * window;
  }
  transform(scratch.values);
  for (std::size_t bin = 0; bin < std::min(bins.size(), count / 2); ++bin) {
    bins[bin] = static_cast<float>((std::abs(scratch.values[bin]) * kScale) / static_cast<double>(count));
  }
}

AudioWindow::AudioWindow(std::uint32_t sample_rate, std::uint32_t channels, double seconds)
    : sample_rate_(std::max<std::uint32_t>(sample_rate, 1)),
      channels_(std::max<std::uint32_t>(channels, 1)),
      capacity_(std::max<std::size_t>(static_cast<std::size_t>(std::max(seconds, 0.0) * sample_rate_), 1)),
      samples_(capacity_ * channels_) {}

double AudioWindow::start() const noexcept {
  return static_cast<double>(first_frame_) / sample_rate_;
}

double AudioWindow::end() const noexcept {
  return static_cast<double>(first_frame_ + static_cast<std::int64_t>(frames_)) / sample_rate_;
}

void AudioWindow::restart(double time) noexcept {
  first_frame_ = std::llround(time * sample_rate_);
  frames_ = 0;
}

void AudioWindow::append(std::span<const float> interleaved) noexcept {
  const std::size_t incoming = interleaved.size() / channels_;
  for (std::size_t index = 0; index < incoming; ++index) {
    // Where this frame goes in the ring: by its position in the stream.
    const std::int64_t position = first_frame_ + static_cast<std::int64_t>(frames_);
    const std::size_t slot = slot_of(position, capacity_);
    for (std::uint32_t channel = 0; channel < channels_; ++channel) {
      samples_[(slot * channels_) + channel] = interleaved[(index * channels_) + channel];
    }
    if (frames_ < capacity_) {
      ++frames_;
    } else {
      ++first_frame_;  // full: the oldest frame has just been written over
    }
  }
}

float AudioWindow::sample(std::int64_t frame, std::uint32_t channel) const noexcept {
  if (frame < first_frame_ || frame >= first_frame_ + static_cast<std::int64_t>(frames_)) {
    return 0.0F;
  }
  const std::size_t slot = slot_of(frame, capacity_);
  return samples_[(slot * channels_) + channel];
}

void AudioWindow::read(double time, std::size_t frames, bool mono, std::vector<float>& out) const {
  const auto first = static_cast<std::int64_t>(std::floor(time * sample_rate_));
  const std::uint32_t out_channels = mono ? 1 : channels_;
  out.assign(frames * out_channels, 0.0F);
  for (std::size_t index = 0; index < frames; ++index) {
    const std::int64_t frame = first + static_cast<std::int64_t>(index);
    if (mono) {
      float sum = 0.0F;
      for (std::uint32_t channel = 0; channel < channels_; ++channel) {
        sum += sample(frame, channel);
      }
      out[index] = sum / static_cast<float>(channels_);
    } else {
      for (std::uint32_t channel = 0; channel < channels_; ++channel) {
        out[(index * channels_) + channel] = sample(frame, channel);
      }
    }
  }
}

void AudioWindow::spectrum(double time, std::size_t size, bool mono, std::vector<float>& out,
                           SpectrumScratch& scratch) const {
  const std::size_t count = power_of_two_at_most(size);
  const std::size_t bins = count / 2;
  const std::uint32_t out_channels = mono ? 1 : channels_;
  const std::int64_t first =
      static_cast<std::int64_t>(std::floor(time * sample_rate_)) - static_cast<std::int64_t>(count / 2);
  out.assign(bins * out_channels, 0.0F);
  std::vector<float>& one = scratch.samples;
  std::vector<float>& magnitudes = scratch.magnitudes;
  one.resize(count);
  magnitudes.resize(bins);
  for (std::uint32_t channel = 0; channel < out_channels; ++channel) {
    for (std::size_t index = 0; index < count; ++index) {
      const std::int64_t frame = first + static_cast<std::int64_t>(index);
      if (mono) {
        float sum = 0.0F;
        for (std::uint32_t source = 0; source < channels_; ++source) {
          sum += sample(frame, source);
        }
        one[index] = sum / static_cast<float>(channels_);
      } else {
        one[index] = sample(frame, channel);
      }
    }
    magnitude_spectrum(one, magnitudes, scratch);
    for (std::size_t bin = 0; bin < bins; ++bin) {
      out[(bin * out_channels) + channel] = magnitudes[bin];
    }
  }
}

}  // namespace foc::video
