// The building blocks of the arithmetic built more than once (core/simd/simd.h): the allocator's
// blocks start on the widest vector, and the lanes are picked and turned over as their names say.
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

#include "core/simd/simd.h"
#include "testing.h"

namespace {

using foc::simd::Doubles;

bool lanes_are(const Doubles& value, const std::array<double, Doubles::kLanes>& expected) {
  bool same = true;
  for (std::size_t lane = 0; lane < Doubles::kLanes; ++lane) {
    same = same &&
           std::bit_cast<std::uint64_t>(value.lane[lane]) == std::bit_cast<std::uint64_t>(expected.at(lane));
  }
  return same;
}

FOC_TEST(simd_vectors_start_on_the_widest_vector) {
  bool aligned = true;
  for (std::size_t count = 1; count < 40; ++count) {
    const foc::simd::Vector<double> values(count);
    aligned = aligned && std::bit_cast<std::uintptr_t>(values.data()) % foc::simd::kWidestVector == 0;
  }
  FOC_CHECK(aligned);
}

FOC_TEST(simd_lanes_are_picked_and_turned_over_in_order) {
  const Doubles left{{1.0, 2.0, 3.0, 4.0}};
  const Doubles right{{5.0, 6.0, 7.0, 8.0}};
  FOC_CHECK(lanes_are(foc::simd::evens(left, right), {1.0, 5.0, 3.0, 7.0}));
  FOC_CHECK(lanes_are(foc::simd::odds(left, right), {2.0, 6.0, 4.0, 8.0}));
  FOC_CHECK(lanes_are(foc::simd::low_halves(left, right), {1.0, 2.0, 5.0, 6.0}));
  FOC_CHECK(lanes_are(foc::simd::high_halves(left, right), {3.0, 4.0, 7.0, 8.0}));
  FOC_CHECK(lanes_are(foc::simd::backwards(left), {4.0, 3.0, 2.0, 1.0}));
  const std::array<Doubles, 4> columns = foc::simd::turned_over(
      {left, right, Doubles{{9.0, 10.0, 11.0, 12.0}}, Doubles{{13.0, 14.0, 15.0, 16.0}}});
  FOC_CHECK(lanes_are(columns[0], {1.0, 5.0, 9.0, 13.0}));
  FOC_CHECK(lanes_are(columns[1], {2.0, 6.0, 10.0, 14.0}));
  FOC_CHECK(lanes_are(columns[2], {3.0, 7.0, 11.0, 15.0}));
  FOC_CHECK(lanes_are(columns[3], {4.0, 8.0, 12.0, 16.0}));
}

}  // namespace
