// Layout C's places on the cast picture's 1920x1080 canvas: the visualizer and its seek bar
// above; along the bottom the band - the releases played before (left), the current cover and
// its text (the middle), the releases to come (right). Pure arithmetic, the same for any style
// of drawing the covers (flat now; jewel cases later), unit tested.
//
// Two arrangements: the text beside the current cover (C2) or over it (C3). The current
// cover's place in the middle: left of the text, centered (C2: the text on both sides of it),
// right of it, or filling the whole middle. The grids: columns (none: 0) by rows; slot 0 is the
// nearest release - the column next to the middle, top first - then down, then outward. Its covers
// are as large as the band and the middle allow, or a share of that (the size); the spaces between
// them are shares of a cover, so that a layout looks the same whatever its columns and rows.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace foc::video::layout {

// A box on the canvas, in canvas units.
struct Box {
  float left = 0.0F;
  float top = 0.0F;
  float right = 0.0F;
  float bottom = 0.0F;
  [[nodiscard]] constexpr float width() const noexcept { return right - left; }
  [[nodiscard]] constexpr float height() const noexcept { return bottom - top; }
  [[nodiscard]] constexpr bool empty() const noexcept { return !(right > left) || !(bottom > top); }
};

// The cast picture's layout: today's (the cover beside six lines under the visualizer), or C.
enum class Arrangement : std::uint8_t {
  Classic,  // Now playing (the user-facing names: Render > Layout)
  Beside,   // C2: the Timeline, its text beside the current cover
  Over      // C3: the Timeline, its text over the current cover
};
// Where the current cover is in the band's middle.
enum class CoverPlace : std::uint8_t { Left, Middle, Right, Fill };

inline constexpr std::uint32_t kMostColumns = 4;
inline constexpr std::uint32_t kMostRows = 3;
inline constexpr std::uint32_t kMostSlots = kMostColumns * kMostRows;  // a side's

inline constexpr float kCanvasWidth = 1920.0F;
inline constexpr float kCanvasHeight = 1080.0F;

// The side covers' size and the spaces between them, percent: the size of the largest that fits, the
// spaces of a cover's side. A jewel case needs little more than its slot: turned, it gets narrower
// about as fast as its spine comes into view. The usual spaces keep cases of the usual thickness and
// tilt apart, whatever their discs and motion (tests/test_case_view.cpp); the thickest, lively, need
// 14% across and 10% down.
inline constexpr std::uint32_t kLeastSize = 50;
inline constexpr std::uint32_t kMostSize = 100;
inline constexpr std::uint32_t kMostSpacing = 60;
inline constexpr std::uint32_t kUsualAcross = 10;
inline constexpr std::uint32_t kUsualDown = 6;

struct BandShape {
  Arrangement arrangement = Arrangement::Beside;
  CoverPlace place = CoverPlace::Left;
  std::uint32_t columns = 2;            // 0 - kMostColumns
  std::uint32_t rows = 2;               // 1 - kMostRows
  std::uint32_t size = kMostSize;       // kLeastSize - kMostSize
  std::uint32_t across = kUsualAcross;  // 0 - kMostSpacing: between the columns
  std::uint32_t down = kUsualDown;      // 0 - kMostSpacing: between the rows
};

struct BandGeometry {
  Box visualiser;  // the visualizer's place
  Box bar;         // the seek bar: the visualizer's width
  Box times;       // elapsed (left) and total (right), under the bar
  Box band;        // the band along the bottom
  Box middle;      // between the grids
  Box cover;       // the current cover: a square, or the whole middle (Fill)
  Box text;        // the text; C2 with the cover centered: its first lines, right-aligned
  Box text_after;  // C2 with the cover centered: the later lines; empty otherwise
  std::array<Box, kMostSlots> history{};  // the releases before: slot 0 the nearest
  std::array<Box, kMostSlots> next{};     // the releases to come: slot 0 the nearest
  std::uint32_t slots = 0;                // a side's slots in use (columns x rows)
  float cell = 0.0F;                      // a slot's side
  bool narrowed = false;                  // the columns hold the covers' size back, not the rows
  // The text is split either side of the cover (C2, the cover centered).
  [[nodiscard]] constexpr bool split() const noexcept { return !text_after.empty(); }
};

namespace band {
inline constexpr float kMargin = 24.0F;
inline constexpr float kVisualiserBottom = 640.0F;
inline constexpr float kBarTop = 654.0F;
inline constexpr float kBarBottom = 662.0F;
inline constexpr float kTimesTop = 670.0F;
inline constexpr float kTimesBottom = 702.0F;
inline constexpr float kTop = 712.0F;
inline constexpr float kGridInset = 12.0F;           // above and below the grids, at least
inline constexpr float kMiddleGap = 24.0F;           // between a grid and the middle: as the margin
inline constexpr float kMiddleInset = 16.0F;         // the middle, from the band's top and bottom
inline constexpr float kLeastMiddle = 640.0F;        // the grids shrink to leave the middle this wide
inline constexpr float kLeastSplitMiddle = 1120.0F;  // C2 centered: the cover and two columns of text
inline constexpr float kCoverInset = 18.0F;          // the current cover's square, inside the middle
inline constexpr float kCoverLead = 48.0F;           // the square from the middle's side
inline constexpr float kTextGap = 36.0F;             // between the square and the text beside it
inline constexpr float kTextInset = 40.0F;           // text over a cover, from its side
inline constexpr float kTextEnd = 16.0F;             // the text's far end, from the middle's side
// Today's layout (layout_painter.h): only its visualizer's place and its cover's side are asked here.
inline constexpr float kClassicCover = 240.0F;
inline constexpr Box kClassicVisualiser{.left = 60.0F, .top = 60.0F, .right = 1860.0F, .bottom = 700.0F};
}  // namespace band

// The part of a `width` x `height` picture (shares of it, 0-1) that fills `box` without
// stretching: its middle, cut to the box's shape. The whole picture where nothing is known.
[[nodiscard]] constexpr Box fill_crop(const Box& box, float width, float height) noexcept {
  constexpr Box kWhole{.left = 0.0F, .top = 0.0F, .right = 1.0F, .bottom = 1.0F};
  if (box.empty() || !(width > 0.0F) || !(height > 0.0F)) {
    return kWhole;
  }
  const float shape = box.width() / box.height();
  const float own = width / height;
  if (own > shape) {  // wider than the box: its sides cut
    const float kept = shape / own;
    const float cut = (1.0F - kept) / 2.0F;
    return Box{.left = cut, .top = 0.0F, .right = cut + kept, .bottom = 1.0F};
  }
  const float kept = own / shape;  // taller: its top and bottom cut
  const float cut = (1.0F - kept) / 2.0F;
  return Box{.left = 0.0F, .top = cut, .right = 1.0F, .bottom = cut + kept};
}

// The visualizer's place in an arrangement.
[[nodiscard]] constexpr Box visualiser_area(Arrangement arrangement) noexcept {
  if (arrangement == Arrangement::Classic) {
    return band::kClassicVisualiser;
  }
  return Box{.left = band::kMargin,
             .top = band::kMargin,
             .right = kCanvasWidth - band::kMargin,
             .bottom = band::kVisualiserBottom};
}

// Every place of layout C for `shape` (an arrangement of Classic is taken as C2).
[[nodiscard]] constexpr BandGeometry band_geometry(const BandShape& shape) noexcept {
  using namespace band;
  BandGeometry geometry;
  const std::uint32_t columns = std::min(shape.columns, kMostColumns);
  const std::uint32_t rows = std::clamp(shape.rows, 1U, kMostRows);
  geometry.visualiser = visualiser_area(Arrangement::Beside);
  geometry.bar = Box{.left = kMargin, .top = kBarTop, .right = kCanvasWidth - kMargin, .bottom = kBarBottom};
  geometry.times =
      Box{.left = kMargin, .top = kTimesTop, .right = kCanvasWidth - kMargin, .bottom = kTimesBottom};
  geometry.band = Box{.left = 0.0F, .top = kTop, .right = kCanvasWidth, .bottom = kCanvasHeight};

  // The grids: cells as large as the rows allow, smaller where the columns would leave the
  // middle too narrow; then the size's share of that. A column is a cell and its space wide, the
  // space half on each side; what the covers leave is the middle's.
  float pitch = 0.0F;
  if (columns != 0) {
    const auto row_count = static_cast<float>(rows);
    const auto column_count = static_cast<float>(columns);
    constexpr float kPercent = 100.0F;
    const float across = static_cast<float>(std::min(shape.across, kMostSpacing)) / kPercent;
    const float down = static_cast<float>(std::min(shape.down, kMostSpacing)) / kPercent;
    const float size = static_cast<float>(std::clamp(shape.size, kLeastSize, kMostSize)) / kPercent;
    const float tallest = geometry.band.height() - (2.0F * kGridInset);
    const float by_rows = tallest / (row_count + ((row_count - 1.0F) * down));
    const bool split = shape.arrangement != Arrangement::Over && shape.place == CoverPlace::Middle;
    const float least = split ? kLeastSplitMiddle : kLeastMiddle;
    const float side_room = (kCanvasWidth - (2.0F * kMargin) - (2.0F * kMiddleGap) - least) / 2.0F;
    const float by_columns = side_room / (column_count * (1.0F + across));
    geometry.narrowed = by_columns < by_rows;
    geometry.cell = std::min(by_rows, by_columns) * size;
    pitch = geometry.cell * (1.0F + across);
    const float row_pitch = geometry.cell * (1.0F + down);
    const float grid_height = geometry.cell + ((row_count - 1.0F) * row_pitch);
    const float grid_top = geometry.band.top + ((geometry.band.height() - grid_height) / 2.0F);
    const float beside = (geometry.cell * across) / 2.0F;  // the square, centered in its column
    geometry.slots = columns * rows;
    const float next_left = kCanvasWidth - kMargin - (column_count * pitch);
    for (std::uint32_t slot = 0; slot < geometry.slots; ++slot) {
      const std::uint32_t column_out = slot / rows;  // columns away from the middle
      const auto outward = static_cast<float>(column_out);
      const float top = grid_top + (static_cast<float>(slot % rows) * row_pitch);
      const float history_left = kMargin + ((column_count - 1.0F - outward) * pitch) + beside;
      const float next_square = next_left + (outward * pitch) + beside;
      geometry.history.at(slot) = Box{.left = history_left,
                                      .top = top,
                                      .right = history_left + geometry.cell,
                                      .bottom = top + geometry.cell};
      geometry.next.at(slot) = Box{.left = next_square,
                                   .top = top,
                                   .right = next_square + geometry.cell,
                                   .bottom = top + geometry.cell};
    }
  }
  const float grid_width = static_cast<float>(columns) * pitch;
  geometry.middle = Box{.left = kMargin + grid_width + kMiddleGap,
                        .top = geometry.band.top + kMiddleInset,
                        .right = kCanvasWidth - kMargin - grid_width - kMiddleGap,
                        .bottom = geometry.band.bottom - kMiddleInset};

  // The current cover, and the text beside or over it.
  const Box& middle = geometry.middle;
  const float side = std::max(0.0F, middle.height() - (2.0F * kCoverInset));
  const float square_top = middle.top + kCoverInset;
  const auto square_at = [side, square_top](float left) {
    return Box{.left = left, .top = square_top, .right = left + side, .bottom = square_top + side};
  };
  const bool over = shape.arrangement == Arrangement::Over;
  switch (shape.place) {
    case CoverPlace::Left:
      geometry.cover = square_at(middle.left + kCoverLead);
      geometry.text = Box{.left = over ? geometry.cover.left + kTextInset : geometry.cover.right + kTextGap,
                          .top = middle.top,
                          .right = middle.right - kTextEnd,
                          .bottom = middle.bottom};
      break;
    case CoverPlace::Right:
      geometry.cover = square_at(middle.right - kCoverLead - side);
      geometry.text = Box{.left = middle.left + (over ? kTextInset : kTextEnd),
                          .top = middle.top,
                          .right = over ? geometry.cover.right - kTextInset : geometry.cover.left - kTextGap,
                          .bottom = middle.bottom};
      break;
    case CoverPlace::Middle: {
      const float centered = ((middle.left + middle.right) / 2.0F) - (side / 2.0F);
      geometry.cover = square_at(centered);
      if (over) {
        geometry.text = Box{.left = geometry.cover.left + kTextInset,
                            .top = middle.top,
                            .right = middle.right - kTextEnd,
                            .bottom = middle.bottom};
      } else {
        geometry.text = Box{.left = middle.left + kTextEnd,
                            .top = middle.top,
                            .right = geometry.cover.left - kTextGap,
                            .bottom = middle.bottom};
        geometry.text_after = Box{.left = geometry.cover.right + kTextGap,
                                  .top = middle.top,
                                  .right = middle.right - kTextEnd,
                                  .bottom = middle.bottom};
      }
      break;
    }
    case CoverPlace::Fill:  // (beside or over: the cover fills the middle, the text over it)
      geometry.cover = middle;
      geometry.text = Box{.left = middle.left + kTextInset,
                          .top = middle.top,
                          .right = middle.right - kTextInset,
                          .bottom = middle.bottom};
      break;
  }
  return geometry;
}

// The pixels the current cover is decoded at, its longer side: as large as the layout shows it at an
// output `scale` pixels to a canvas unit (Now playing: its square; the Timeline: its box - at Fill,
// the middle's width, the cover cut to it), at most kMostCoverPixels - the tallest picture's height:
// nothing on a 2160p picture needs more (the user, 2026-12-09). (Never more than the art itself
// either: the decoder does not enlarge.)
inline constexpr std::uint32_t kMostCoverPixels = 2160;
[[nodiscard]] constexpr std::uint32_t cover_pixels(const BandShape& shape, float scale) noexcept {
  float side = band::kClassicCover;
  if (shape.arrangement != Arrangement::Classic) {
    const Box cover = band_geometry(shape).cover;
    side = cover.width() > cover.height() ? cover.width() : cover.height();
  }
  const float pixels = (side * scale) + 0.999F;  // (up: never a pixel short)
  if (!(pixels >= 1.0F)) {
    return 1;
  }
  return pixels >= static_cast<float>(kMostCoverPixels) ? kMostCoverPixels
                                                        : static_cast<std::uint32_t>(pixels);
}

}  // namespace foc::video::layout
