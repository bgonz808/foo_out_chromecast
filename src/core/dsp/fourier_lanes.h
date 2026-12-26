// RealFourier's transform (core/dsp/fourier.h) done for simd::Doubles::kLanes sets of real values at
// once (core/simd/simd.h): the adaptive shed's short analyses, some fifty a block of each channel.
// Each lane's arithmetic is RealFourier's, step for step, with its tables - so its bins are the same,
// to the bit - only with the lanes' values side by side, so that one vector instruction does a step
// for all of them. Kernels, inlined into each build of their caller.
#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "core/attributes.h"
#include "core/dsp/fourier.h"
#include "core/simd/simd.h"

namespace foc::dsp {

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): within the length/2 values of the
// planes the caller passes, and the transform's own tables.

// The transform of the length/2 complex values in `real` and `imag` (the lanes' values 2k and 2k+1
// as value k's parts: RealFourier's packing), in place.
FOC_SIMD_KERNEL void half_transform_lanes(const RealFourier& fourier, simd::Doubles* FOC_RESTRICT real,
                                          simd::Doubles* FOC_RESTRICT imag) noexcept {
  const std::size_t count = fourier.length() / 2;
  const std::uint32_t* const swaps = fourier.swaps().data();
  for (std::size_t index = 0; index < fourier.swaps().size(); index += 2) {
    std::swap(real[swaps[index]], real[swaps[index + 1]]);
    std::swap(imag[swaps[index]], imag[swaps[index + 1]]);
  }
  const std::complex<double>* const turns = fourier.half_turns().data();
  for (std::size_t length = 2; length <= count; length *= 2) {
    const std::size_t half = length / 2;
    const std::size_t stride = count / length;
    for (std::size_t start = 0; start < count; start += length) {
      for (std::size_t index = 0; index < half; ++index) {
        const simd::Doubles turn_real = simd::splat(turns[index * stride].real());
        const simd::Doubles turn_imag = simd::splat(turns[index * stride].imag());
        const std::size_t low = start + index;
        const std::size_t high = low + half;
        const simd::Doubles turned_real = (real[high] * turn_real) - (imag[high] * turn_imag);
        const simd::Doubles turned_imag = (real[high] * turn_imag) + (imag[high] * turn_real);
        const simd::Doubles even_real = real[low];
        const simd::Doubles even_imag = imag[low];
        real[low] = even_real + turned_real;
        imag[low] = even_imag + turned_imag;
        real[high] = even_real - turned_real;
        imag[high] = even_imag - turned_imag;
      }
    }
  }
}

// Bin `bin` (1 to length/2 - 1) of each lane's transform, from the planes half_transform_lanes made:
// RealFourier::transform's split.
FOC_SIMD_KERNEL void bin_lanes(const RealFourier& fourier, const simd::Doubles* real,
                               const simd::Doubles* imag, std::size_t bin, simd::Doubles& out_real,
                               simd::Doubles& out_imag) noexcept {
  const std::size_t other = (fourier.length() / 2) - bin;
  const simd::Doubles half = simd::splat(0.5);
  const simd::Doubles even_real = half * (real[bin] + real[other]);
  const simd::Doubles even_imag = half * (imag[bin] - imag[other]);
  const simd::Doubles odd_real = half * (imag[bin] + imag[other]);
  const simd::Doubles odd_imag = simd::splat(-0.5) * (real[bin] - real[other]);
  const std::complex<double> turn = fourier.turns()[bin];
  const simd::Doubles turn_real = simd::splat(turn.real());
  const simd::Doubles turn_imag = simd::splat(turn.imag());
  out_real = even_real + ((odd_real * turn_real) - (odd_imag * turn_imag));
  out_imag = even_imag + ((odd_real * turn_imag) + (odd_imag * turn_real));
}

// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

}  // namespace foc::dsp
