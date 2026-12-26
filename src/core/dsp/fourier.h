// The discrete Fourier transform, for the few places that look at a spectrum: the
// cast picture's audio analysis (core/video/host/audio_window.h) and the adaptive sound
// shed (core/sound/adaptive_shed.h). Radix 2, in place; small and plain - the lengths
// used are up to a few thousand.
#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "core/attributes.h"
#include "core/simd/simd.h"

namespace foc::dsp {

// The transform of `values`, in place; their number is a power of two.
void fourier_transform(std::span<std::complex<double>> values) noexcept;

// The transform of real values of one length, for many of them a second (the adaptive shed: about
// fifty a block of each channel): its order and turns worked out once, and done as a transform of
// half as many complex values (the even values as the real parts, the odd as the imaginary), split
// apart after - half the work of the plain one. From kPlanar on, the steps are done a vector at a
// time (fourier.cpp), each value's arithmetic the same as one at a time - so the same bins, to the
// bit, in every build.
class RealFourier {
 public:
  static constexpr std::size_t kPlanar = 32;

  explicit RealFourier(std::size_t length);  // a power of two, at least 4

  [[nodiscard]] std::size_t length() const noexcept { return length_; }

  // Bins 0 to bins.size() - 1 (at most length/2 + 1) of the transform of `values` (length() of them).
  void transform(std::span<const double> values, std::span<std::complex<double>> bins) noexcept;

  // Its tables, for the same transform done in lanes (core/dsp/fourier_lanes.h).
  [[nodiscard]] std::span<const std::uint32_t> swaps() const noexcept FOC_LIFETIMEBOUND { return swaps_; }
  [[nodiscard]] std::span<const std::complex<double>> half_turns() const noexcept FOC_LIFETIMEBOUND {
    return half_turns_;
  }
  [[nodiscard]] std::span<const std::complex<double>> turns() const noexcept FOC_LIFETIMEBOUND {
    return turns_;
  }

 private:
  void half_transform() noexcept;  // of work_, in place

  std::size_t length_;
  std::vector<std::uint32_t> swaps_;              // pairs to swap for the bit-reversed order
  std::vector<std::complex<double>> half_turns_;  // e^(-2 pi i k / (length/2)), k < length/4
  std::vector<std::complex<double>> turns_;       // e^(-2 pi i k / length), k <= length/2
  std::vector<std::complex<double>> work_;        // length/2, under kPlanar
  // From kPlanar on (fourier.cpp): where packed values 4j to 4j+3 go in the four blocks' planes; the
  // last two steps' turns, real parts then imaginary; turns_ 1 on, the same; the planes.
  std::vector<std::uint32_t> slots_;
  simd::Vector<double> last_turns_;
  simd::Vector<double> split_turns_;
  simd::Vector<double> planes_;
};

}  // namespace foc::dsp
