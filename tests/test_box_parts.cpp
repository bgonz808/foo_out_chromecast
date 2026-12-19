// The parts of a picture drawn again (core/video/layout/box_parts.h): overlapping and near boxes joined,
// far ones kept apart, at most as many as asked (the cheapest joined), never overlapping, every box
// inside one of them.
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/box_parts.h"
#include "testing.h"

namespace {

using foc::video::layout::Box;
using foc::video::layout::join_boxes;

constexpr float kGap = 8.0F;

Box box(float left, float top, float right, float bottom) {
  return Box{.left = left, .top = top, .right = right, .bottom = bottom};
}

bool inside(const Box& small, const Box& large) {
  return large.left <= small.left && large.top <= small.top && small.right <= large.right &&
         small.bottom <= large.bottom;
}

bool apart(const Box& one, const Box& other) {
  return one.right <= other.left || other.right <= one.left || one.bottom <= other.top ||
         other.bottom <= one.top;
}

FOC_TEST(parts_join_overlapping_and_near_boxes) {
  std::array<Box, 2> overlapping{box(0, 0, 100, 100), box(50, 50, 150, 150)};
  FOC_CHECK(join_boxes(overlapping, kGap, 4) == 1);
  FOC_CHECK(inside(box(0, 0, 150, 150), overlapping[0]) && inside(overlapping[0], box(0, 0, 150, 150)));
  std::array<Box, 2> near{box(0, 0, 100, 100), box(105, 0, 200, 100)};
  FOC_CHECK(join_boxes(near, kGap, 4) == 1);
  std::array<Box, 3> chain{box(0, 0, 100, 100), box(400, 0, 500, 100), box(95, 0, 405, 20)};
  FOC_CHECK(join_boxes(chain, kGap, 4) == 1);  // (the first two reach each other through the third)
}

FOC_TEST(parts_keep_far_boxes_apart) {
  std::array<Box, 3> far{box(0, 0, 100, 100), box(300, 0, 400, 100), box(0, 300, 100, 400)};
  FOC_CHECK(join_boxes(far, kGap, 4) == 3);
  std::array<Box, 3> with_empty{box(0, 0, 100, 100), box(50, 50, 50, 90), box(300, 0, 400, 100)};
  FOC_CHECK(join_boxes(with_empty, kGap, 4) == 2);  // (an empty box: none)
}

FOC_TEST(parts_at_most_as_many_as_asked_the_cheapest_joined) {
  // Two close pairs far from each other: asked for two, each pair is joined, not the far ones.
  std::array<Box, 4> boxes{box(0, 0, 100, 100), box(150, 0, 250, 100), box(1000, 0, 1100, 100),
                           box(1150, 0, 1250, 100)};
  const std::size_t count = join_boxes(boxes, kGap, 2);
  FOC_CHECK(count == 2);
  const bool left_first = boxes[0].left < boxes[1].left;
  const Box& left = left_first ? boxes[0] : boxes[1];
  const Box& right = left_first ? boxes[1] : boxes[0];
  FOC_CHECK(inside(left, box(0, 0, 250, 100)) && inside(right, box(1000, 0, 1250, 100)));
}

FOC_TEST(parts_never_overlap_and_hold_every_box) {
  std::uint32_t seed = 12345;
  const auto next = [&seed](float most) {
    seed = (seed * 1664525U) + 1013904223U;
    return static_cast<float>(seed >> 8U) / static_cast<float>(1U << 24U) * most;
  };
  for (int round = 0; round < 200; ++round) {
    std::array<Box, 24> boxes{};
    for (Box& one : boxes) {
      const float left = next(3800.0F);
      const float top = next(700.0F);
      one = box(left, top, left + 10.0F + next(300.0F), top + 10.0F + next(300.0F));
    }
    const std::array<Box, 24> given = boxes;
    const std::size_t count = join_boxes(boxes, kGap, 4);
    FOC_CHECK(count >= 1 && count <= 4);
    const std::span<const Box> parts = std::span(boxes).first(count);
    for (std::size_t one = 0; one < count; ++one) {
      for (std::size_t other = one + 1; other < count; ++other) {
        FOC_CHECK(apart(parts[one], parts[other]));
      }
    }
    for (const Box& one : given) {
      bool held = false;
      for (const Box& part : parts) {
        held = held || inside(one, part);
      }
      FOC_CHECK(held);
    }
  }
}

}  // namespace
