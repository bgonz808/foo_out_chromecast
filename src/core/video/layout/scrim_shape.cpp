#include "core/video/layout/scrim_shape.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>

#include "core/video/layout/band_grid.h"

namespace foc::video::layout {
namespace {

constexpr float kSame = 0.01F;  // canvas units: two places this near are one
constexpr float kHalf = 0.5F;

struct Point {
  float x = 0.0F;
  float y = 0.0F;
};

bool same(float one, float other) noexcept {
  return std::fabs(one - other) < kSame;
}

}  // namespace

std::size_t scrim_outline(std::span<const Box> rows, float radius, std::span<ScrimCorner> out) noexcept {
  std::array<Box, kMostScrimRows> kept{};
  std::size_t count = 0;
  for (const Box& row : rows) {
    if (count < kept.size() && !row.empty()) {
      kept.at(count) = row;
      if (count > 0) {
        kept.at(count).top = kept.at(count - 1).bottom;  // (no gap between: one shape)
      }
      ++count;
    }
  }
  if (count == 0) {
    return 0;
  }
  // The outline's points: down the right side, row by row, then up the left.
  std::array<Point, kMostScrimCorners> points{};
  std::size_t made = 0;
  for (std::size_t at = 0; at < count; ++at) {
    points.at(made++) = Point{.x = kept.at(at).right, .y = kept.at(at).top};
    points.at(made++) = Point{.x = kept.at(at).right, .y = kept.at(at).bottom};
  }
  for (std::size_t at = count; at > 0; --at) {
    points.at(made++) = Point{.x = kept.at(at - 1).left, .y = kept.at(at - 1).bottom};
    points.at(made++) = Point{.x = kept.at(at - 1).left, .y = kept.at(at - 1).top};
  }
  // Points on the straight line between their neighbours (or on one) are no corners.
  std::array<Point, kMostScrimCorners> corners{};
  std::size_t kept_corners = 0;
  for (std::size_t at = 0; at < made; ++at) {
    const Point& before = points.at((at + made - 1) % made);
    const Point& here = points.at(at);
    const Point& after = points.at((at + 1) % made);
    const bool upright = same(before.x, here.x) && same(here.x, after.x);
    const bool level = same(before.y, here.y) && same(here.y, after.y);
    const bool twice = same(here.x, after.x) && same(here.y, after.y);
    if (!upright && !level && !twice) {
      corners.at(kept_corners++) = here;
    }
  }
  // Start from the top left: the last of the list (up the left side) comes round to it.
  std::size_t written = 0;
  const std::size_t first = kept_corners - 1;
  for (std::size_t step = 0; step < kept_corners && written < out.size(); ++step) {
    const std::size_t at = (first + step) % kept_corners;
    const Point& before = corners.at((at + kept_corners - 1) % kept_corners);
    const Point& here = corners.at(at);
    const Point& after = corners.at((at + 1) % kept_corners);
    const float in_x = here.x - before.x;
    const float in_y = here.y - before.y;
    const float out_x = after.x - here.x;
    const float out_y = after.y - here.y;
    const float side_in = std::hypot(in_x, in_y);
    const float side_out = std::hypot(out_x, out_y);
    out[written++] =
        ScrimCorner{.x = here.x,
                    .y = here.y,
                    .radius = std::max(0.0F, std::min({radius, side_in * kHalf, side_out * kHalf})),
                    .outward = (in_x * out_y) - (in_y * out_x) > 0.0F};
  }
  return written;
}

}  // namespace foc::video::layout
