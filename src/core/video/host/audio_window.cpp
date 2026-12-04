#include "audio_window.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <new>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

#include "core/diagnostics/moved_bytes.h"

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

// `value` / `by`, rounded towards minus infinity (`by` > 0).
std::int64_t floor_divide(std::int64_t value, std::int64_t by) noexcept {
  const std::int64_t quotient = value / by;
  return (value % by != 0 && value < 0) ? quotient - 1 : quotient;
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

AudioWindow::AudioWindow(std::uint32_t sample_rate, std::uint32_t channels, Limits limits)
    : sample_rate_(std::max<std::uint32_t>(sample_rate, 1)),
      channels_(std::max<std::uint32_t>(channels, 1)),
      limits_(limits),
      page_frames_(std::max<std::size_t>(limits.page_bytes / (sizeof(float) * channels_), 1)) {
  const std::size_t page_bytes = page_frames_ * channels_ * sizeof(float);
  const std::size_t limit = std::max<std::size_t>(limits.most_bytes / page_bytes, 2);
  slots_.resize(limit);  // (empty: their room is had as it is wanted)
  spare_.resize(limit);  // (so that moving room in and out allocates nothing)
  figures_.page_bytes = page_bytes;
  figures_.limit_pages = limit;
}

double AudioWindow::start() const noexcept {
  return static_cast<double>(first_frame_) / sample_rate_;
}

double AudioWindow::end() const noexcept {
  return static_cast<double>(first_frame_ + static_cast<std::int64_t>(frames_)) / sample_rate_;
}

void AudioWindow::restart(double time) noexcept {
  while (frames_ > 0) {
    release_oldest();
  }
  first_frame_ = std::llround(time * sample_rate_);
  wanted_from_ = kAllWanted;
}

void AudioWindow::keep_from(double time) noexcept {
  wanted_from_ = static_cast<std::int64_t>(std::floor(time * sample_rate_));
}

std::int64_t AudioWindow::page_of(std::int64_t frame) const noexcept {
  return floor_divide(frame, static_cast<std::int64_t>(page_frames_));
}

std::size_t AudioWindow::slot_of(std::int64_t page) const noexcept {
  const auto size = static_cast<std::int64_t>(slots_.size());
  return static_cast<std::size_t>(((page % size) + size) % size);
}

std::size_t AudioWindow::held_pages() const noexcept {
  if (frames_ == 0) {
    return 0;
  }
  const std::int64_t last = first_frame_ + static_cast<std::int64_t>(frames_) - 1;
  return static_cast<std::size_t>(page_of(last) - page_of(first_frame_) + 1);
}

std::size_t AudioWindow::wanted_pages() const noexcept {
  const std::int64_t end = first_frame_ + static_cast<std::int64_t>(frames_);
  const std::int64_t from = std::max(first_frame_, wanted_from_);
  if (frames_ == 0 || from >= end) {
    return 0;
  }
  return static_cast<std::size_t>(page_of(end - 1) - page_of(from) + 1);
}

void AudioWindow::release_oldest() noexcept {
  const std::int64_t page = page_of(first_frame_);
  const std::int64_t page_end = (page + 1) * static_cast<std::int64_t>(page_frames_);
  const std::int64_t end = first_frame_ + static_cast<std::int64_t>(frames_);
  const std::int64_t until = std::min(page_end, end);
  spare_[spare_count_++] = std::exchange(slots_[slot_of(page)], {});
  frames_ -= static_cast<std::size_t>(until - first_frame_);
  first_frame_ = until;
}

bool AudioWindow::room_for(std::int64_t page) noexcept {
  // Sound no longer wanted, oldest first: its room is used again.
  while (frames_ > 0 && page_of(first_frame_) < page &&
         (page_of(first_frame_) + 1) * static_cast<std::int64_t>(page_frames_) <= wanted_from_) {
    release_oldest();
  }
  // At the most there may be, the oldest goes though it is wanted.
  const auto limit = static_cast<std::int64_t>(slots_.size());
  while (frames_ > 0 && page - page_of(first_frame_) + 1 > limit) {
    const std::int64_t page_end = (page_of(first_frame_) + 1) * static_cast<std::int64_t>(page_frames_);
    const std::int64_t until = std::min(page_end, first_frame_ + static_cast<std::int64_t>(frames_));
    const std::int64_t wanted = until - std::max(first_frame_, wanted_from_);
    if (wanted > 0) {
      figures_.lost += static_cast<std::uint64_t>(wanted);
      figures_.lost_until = static_cast<double>(until) / sample_rate_;
    }
    release_oldest();
  }
  if (spare_count_ == 0 && had_ < slots_.size()) {
    try {
      spare_[spare_count_] = std::vector<float>(page_frames_ * channels_);
      ++spare_count_;
      ++had_;
      ++figures_.grown;
      figures_.most_pages = std::max(figures_.most_pages, had_);
    } catch (const std::bad_alloc&) {
      ++figures_.refused;
    }
  }
  if (spare_count_ == 0 && frames_ > 0 && page_of(first_frame_) < page) {
    // No room to be had: the oldest goes, wanted or not.
    const std::int64_t until = std::min((page_of(first_frame_) + 1) * static_cast<std::int64_t>(page_frames_),
                                        first_frame_ + static_cast<std::int64_t>(frames_));
    const std::int64_t wanted = until - std::max(first_frame_, wanted_from_);
    if (wanted > 0) {
      figures_.lost += static_cast<std::uint64_t>(wanted);
      figures_.lost_until = static_cast<double>(until) / sample_rate_;
    }
    release_oldest();
  }
  if (spare_count_ == 0) {
    return false;
  }
  slots_[slot_of(page)] = std::move(spare_[--spare_count_]);
  return true;
}

void AudioWindow::append(std::span<const float> interleaved) noexcept {
  const std::size_t incoming = interleaved.size() / channels_;
  moved::add(moved::Stage::SoundKept, incoming * channels_ * sizeof(float));
  std::size_t index = 0;
  while (index < incoming) {
    const std::int64_t position = first_frame_ + static_cast<std::int64_t>(frames_);
    const std::int64_t page = page_of(position);
    const auto offset = static_cast<std::size_t>(position - (page * static_cast<std::int64_t>(page_frames_)));
    const std::size_t run = std::min(incoming - index, page_frames_ - offset);
    if ((frames_ == 0 || offset == 0) && !room_for(page)) {
      // No room at all: this stretch passes unheld (it reads as silence).
      first_frame_ = position + static_cast<std::int64_t>(run);
      frames_ = 0;
      index += run;
      continue;
    }
    std::vector<float>& room = slots_[slot_of(page)];
    std::copy_n(interleaved.begin() + static_cast<std::ptrdiff_t>(index * channels_), run * channels_,
                room.begin() + static_cast<std::ptrdiff_t>(offset * channels_));
    frames_ += run;
    index += run;
  }
  most_wanted_ = std::max(most_wanted_, wanted_pages());
}

void AudioWindow::tend(Clock::time_point now) noexcept {
  most_wanted_ = std::max(most_wanted_, wanted_pages());
  if (now - looked_ < limits_.calm) {
    return;
  }
  // Half again the most wanted through the calm, and the page the head comes to next.
  const std::size_t keep = std::max<std::size_t>(most_wanted_ + (most_wanted_ / 2) + 1, 2);
  while (had_ > keep && frames_ > 0 && held_pages() > 1 &&
         (page_of(first_frame_) + 1) * static_cast<std::int64_t>(page_frames_) <= wanted_from_) {
    release_oldest();
  }
  while (had_ > keep && spare_count_ > 0) {
    spare_[--spare_count_] = std::vector<float>();
    --had_;
    ++figures_.let_go;
  }
  most_wanted_ = wanted_pages();
  looked_ = now;
}

AudioWindow::Figures AudioWindow::figures() const noexcept {
  Figures out = figures_;
  out.pages = had_;
  return out;
}

float AudioWindow::sample(std::int64_t frame, std::uint32_t channel) const noexcept {
  if (frame < first_frame_ || frame >= first_frame_ + static_cast<std::int64_t>(frames_)) {
    return 0.0F;
  }
  const std::int64_t page = page_of(frame);
  const auto offset = static_cast<std::size_t>(frame - (page * static_cast<std::int64_t>(page_frames_)));
  return slots_[slot_of(page)][(offset * channels_) + channel];
}

void AudioWindow::read(double time, std::size_t frames, bool mono, std::vector<float>& out) const {
  const auto first = static_cast<std::int64_t>(std::floor(time * sample_rate_));
  const std::uint32_t out_channels = mono ? 1 : channels_;
  out.assign(frames * out_channels, 0.0F);
  moved::add(moved::Stage::SoundRead, frames * out_channels * sizeof(float));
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
  moved::add(moved::Stage::SoundRead, count * out_channels * sizeof(float));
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
