#include "core/video/layout/box_parts.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <span>

#include "core/video/layout/band_grid.h"

namespace foc::video::layout {

namespace {

Box joined(const Box& one, const Box& other) noexcept {
  return Box{.left = std::min(one.left, other.left),
             .top = std::min(one.top, other.top),
             .right = std::max(one.right, other.right),
             .bottom = std::max(one.bottom, other.bottom)};
}

bool near(const Box& one, const Box& other, float gap) noexcept {
  return one.left <= other.right + gap && other.left <= one.right + gap && one.top <= other.bottom + gap &&
         other.top <= one.bottom + gap;
}

float area(const Box& box) noexcept {
  return box.width() * box.height();
}

// `other` into `one`; the last box into `other`'s place.
void join(std::span<Box> boxes, std::size_t& count, std::size_t one, std::size_t other) noexcept {
  boxes[one] = joined(boxes[one], boxes[other]);
  boxes[other] = boxes[count - 1];
  --count;
}

// Joins near boxes until none are (a joined box may come near another).
void join_near(std::span<Box> boxes, std::size_t& count, float gap) noexcept {
  for (bool joining = true; joining;) {
    joining = false;
    for (std::size_t one = 0; one < count && !joining; ++one) {
      for (std::size_t other = one + 1; other < count && !joining; ++other) {
        if (near(boxes[one], boxes[other], gap)) {
          join(boxes, count, one, other);
          joining = true;
        }
      }
    }
  }
}

}  // namespace

std::size_t join_boxes(std::span<Box> boxes, float gap, std::size_t most) noexcept {
  std::size_t count = 0;
  for (std::size_t at = 0; at < boxes.size(); ++at) {
    if (!boxes[at].empty()) {
      boxes[count++] = boxes[at];
    }
  }
  most = std::max<std::size_t>(most, 1);
  for (;;) {
    join_near(boxes, count, gap);
    if (count <= most) {
      return count;
    }
    std::size_t best_one = 0;
    std::size_t best_other = 1;
    float least = std::numeric_limits<float>::max();
    for (std::size_t one = 0; one < count; ++one) {
      for (std::size_t other = one + 1; other < count; ++other) {
        const float added = area(joined(boxes[one], boxes[other])) - area(boxes[one]) - area(boxes[other]);
        if (added < least) {
          least = added;
          best_one = one;
          best_other = other;
        }
      }
    }
    join(boxes, count, best_one, best_other);
  }
}

}  // namespace foc::video::layout
