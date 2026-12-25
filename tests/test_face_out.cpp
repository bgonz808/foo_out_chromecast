// Layout C's Shelf, which releases face out (core/video/layout/face_out.h): about as often as the
// setting says, the same ones each time, and only those the condition is true of.
#include <cstdint>

#include "core/video/layout/face_out.h"
#include "testing.h"

namespace {

using foc::video::layout::condition_true;
using foc::video::layout::FaceOut;
using foc::video::layout::faces_out;

FOC_TEST(face_out_as_often_as_set_the_same_each_time) {
  constexpr std::uint64_t kReleases = 24'000;
  std::uint64_t now_and_then = 0;
  std::uint64_t often = 0;
  std::uint64_t always = 0;
  for (std::uint64_t key = 1; key <= kReleases; ++key) {
    const std::uint64_t release = key * 0x9E3779B97F4A7C15ULL;  // (keys as hashes: anything)
    now_and_then += faces_out(FaceOut::NowAndThen, release, true) ? 1 : 0;
    often += faces_out(FaceOut::Often, release, true) ? 1 : 0;
    always += faces_out(FaceOut::Always, release, true) ? 1 : 0;
    FOC_CHECK(!faces_out(FaceOut::Never, release, true));
    FOC_CHECK(faces_out(FaceOut::Often, release, true) == faces_out(FaceOut::Often, release, true));
  }
  FOC_CHECK(now_and_then > 2'700 && now_and_then < 3'300);  // 1 in 8: 3,000
  FOC_CHECK(often > 7'600 && often < 8'400);                // 1 in 3: 8,000
  FOC_CHECK(always == kReleases);
  // Neighboring keys pick unalike: of 1..24 (Often), some but not all.
  std::uint32_t picked = 0;
  for (std::uint64_t key = 1; key <= 24; ++key) {
    picked += faces_out(FaceOut::Often, key, true) ? 1U : 0U;
  }
  FOC_CHECK(picked > 2 && picked < 16);
}

FOC_TEST(face_out_only_where_the_condition_is_true) {
  FOC_CHECK(!faces_out(FaceOut::Always, 42, false));
  FOC_CHECK(condition_true(L"1") && condition_true(L"yes") && condition_true(L" 5 "));
  FOC_CHECK(!condition_true(L"") && !condition_true(L"   ") && !condition_true(L"0") &&
            !condition_true(L" 0 "));
}

}  // namespace
