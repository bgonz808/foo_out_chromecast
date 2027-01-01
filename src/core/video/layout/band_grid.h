// Layout C's places on the cast picture's 1920x1080 canvas: the visualizer, the whole width; under
// it the band - the releases played before (left), the current cover and its text (the middle), the
// releases to come (right); the seek bar and the times along the picture's bottom or its top. Pure
// arithmetic, the same for any style of drawing the covers (flat or jewel cases), unit tested.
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
// The seek bar and the times: along the picture's bottom, between the visualizer and the band, or
// along its top; tight (the bar the picture's whole width, against its edge, the times on what lies
// beside them) or padded (the bar inset by the margin, its ends rounded, the times on a strip).
enum class BarPlace : std::uint8_t { Bottom, Middle, Top };
enum class BarFit : std::uint8_t { Tight, Padded };
// The seek bar drawn as a bar, or a waveform seekbar's own picture (a taller strip; the bar where none
// is installed or it fails).
enum class BarLook : std::uint8_t { Bar, Waveform };
// A waveform's own background: kept, or left out (its color keyed out: the band shows through).
enum class BarGround : std::uint8_t { Keep, Drop };
// The visualizer: in its own place beside the layout, or the whole picture with the layout laid over it -
// the layout's grounds then cover it by a share (percent; 0: they are left out).
enum class VisualPlace : std::uint8_t { Own, Whole };
inline constexpr std::uint8_t kMostGround = 100;
inline constexpr std::uint8_t kGroundStep = 10;
inline constexpr std::uint8_t kUsualGround = 50;
// A waveform's strip, percent of its usual height.
// The band's height, percent of the picture's (the usual: 368 of 1080 lines); as tall as the seek bar
// and the times leave it at most.
inline constexpr std::uint8_t kLeastBand = 10;
inline constexpr std::uint8_t kUsualBand = 34;
inline constexpr std::uint8_t kMostBand = 100;
inline constexpr std::uint16_t kLeastWave = 50;
inline constexpr std::uint16_t kUsualWave = 100;
inline constexpr std::uint16_t kMostWave = 200;
inline constexpr std::uint16_t kWaveStep = 10;
// The Fill cover's edge: any mix of these (a mask).
namespace fill_edge {
inline constexpr std::uint8_t kSoft = 1U << 0U;     // feathered all round
inline constexpr std::uint8_t kFade = 1U << 1U;     // fading toward the text's side
inline constexpr std::uint8_t kRounded = 1U << 2U;  // its corners rounded
inline constexpr std::uint8_t kFrost = 1U << 3U;    // the art blurring toward its edge
inline constexpr std::uint8_t kShadow = 1U << 4U;   // lifted, a shadow under it
inline constexpr std::uint8_t kAll = 0x1FU;
inline constexpr std::size_t kCount = 5;
}  // namespace fill_edge

// The covers beside the current one as a stack: how much of each the next hides (percent of a cover;
// the most: in 3D, the cases' spines nearly side by side; past it, cases only, Shelf: touching), how
// loosely they lie (percent);
// each turned in the picture's plane (askew, degrees, one way then the other) and away from the
// viewer toward the current cover (perspective, degrees; the flat covers).
inline constexpr std::uint16_t kMostOverlap = 90;
inline constexpr std::uint16_t kShelfOverlap = 100;  // (the step after kMostOverlap)
inline constexpr std::uint16_t kOverlapStep = 1;
inline constexpr std::uint16_t kMostScatter = 100;
inline constexpr std::uint16_t kScatterStep = 5;
inline constexpr std::uint8_t kMostAskew = 15;
inline constexpr std::uint8_t kMostPerspective = 60;
inline constexpr std::uint8_t kPerspectiveStep = 1;

// What lies under the times: their own strip, or tight beside the band (the bar at the bottom or in
// the middle), the band's backdrop. (Never the visualizer: a visualizer drawn on the graphics card is
// set into its place after the layout is drawn - cast_composer.h's fold_visualiser.)
enum class TimesOn : std::uint8_t { Strip, Ground };

inline constexpr std::uint32_t kMostColumns = 10;
inline constexpr std::uint32_t kMostRows = 3;
inline constexpr std::uint32_t kMostSlots = kMostColumns * kMostRows;  // a side's

inline constexpr float kCanvasWidth = 1920.0F;
inline constexpr float kCanvasHeight = 1080.0F;

// The side covers' size and the spaces between them, percent: the size of the largest that fits, the
// spaces of a cover's side. A jewel case needs little more than its slot's width: turned, it gets
// narrower about as fast as its spine comes into view; its slot is as tall as the case is seen. The
// usual spaces keep cases of the usual thickness and tilt apart, whatever their discs and motion
// (tests/test_case_view.cpp); the thickest, lively, need 14% across and 10% down.
inline constexpr std::uint32_t kLeastSize = 50;
inline constexpr std::uint32_t kMostSize = 100;
inline constexpr std::uint32_t kMostSpacing = 60;
inline constexpr std::uint32_t kUsualAcross = 10;
inline constexpr std::uint32_t kUsualDown = 6;

struct BandShape {
  Arrangement arrangement = Arrangement::Beside;
  CoverPlace place = CoverPlace::Left;
  BarPlace bar_place = BarPlace::Bottom;
  BarFit bar_fit = BarFit::Tight;
  BarLook bar_look = BarLook::Bar;
  std::uint32_t columns = 2;            // 0 - kMostColumns
  std::uint32_t rows = 2;               // 1 - kMostRows
  std::uint32_t size = kMostSize;       // kLeastSize - kMostSize
  std::uint32_t across = kUsualAcross;  // 0 - kMostSpacing: between the columns
  std::uint32_t down = kUsualDown;      // 0 - kMostSpacing: between the rows
  std::uint32_t overlap = 0;            // 0 - kMostOverlap: of a column's pitch, taken away (or Shelf)
  float times = 1.0F;                   // the times' size, of their usual (text_look.h's TextSizes)
  float wave = 1.0F;                    // a waveform's strip, of its usual height
  float band = 1.0F;                    // the band's height, of its usual
  // The side covers as jewel cases: their slots as tall as a case is seen (`seen`, of the slot's width:
  // turned and from the camera - case_view.h's seen_share), the band's room less the grid's inset
  // above and below; the cases stand on its floor. Flat covers: squares, centred in the room.
  bool cases = false;
  float seen = 1.0F;
  // Cases at Shelf: a column's pitch, of a cell - two of the setting's cases touching (case_spacing.h's
  // shelf_share), whatever `overlap` says. 0: not a shelf.
  float shelf = 0.0F;
};

struct BandGeometry {
  Box visualiser;  // the visualizer's place: the whole width
  Box bar;         // the seek bar
  Box times;       // elapsed (left) and total (right), on the bar's inner side
  Box band;        // the band, under the visualizer
  Box ground;      // the band's backdrop: the band, and tight, the times beside it
  Box room;        // where the band's covers and middle lie: the band, and tight, the times' row too
  TimesOn times_on = TimesOn::Strip;
  Box middle;      // between the grids, in the room
  Box cover;       // the current cover: a square, or the whole middle (Fill)
  Box text;        // the text; C2 with the cover centered: its first lines, right-aligned
  Box text_after;  // C2 with the cover centered: the later lines; empty otherwise
  std::array<Box, kMostSlots> history{};  // the releases before: slot 0 the nearest
  std::array<Box, kMostSlots> next{};     // the releases to come: slot 0 the nearest
  std::uint32_t slots = 0;  // a side's slots in use: the columns that reach into the picture x rows
  std::uint32_t rows = 0;   // a column's slots
  float cell = 0.0F;        // a slot's width (flat covers: its side)
  float pitch = 0.0F;       // from one column to the next (less than a cell: overlapped)
  bool clipped = false;     // the outer columns run past the picture's sides
  // The text is split either side of the cover (C2, the cover centered).
  [[nodiscard]] constexpr bool split() const noexcept { return !text_after.empty(); }
};

namespace band {
inline constexpr float kMargin = 24.0F;
inline constexpr float kBandHeight = 368.0F;
inline constexpr float kBarHeight = 8.0F;
inline constexpr float kWaveHeight = 48.0F;       // a waveform's strip
inline constexpr float kTimesHeight = 32.0F;      // their box, at their usual size (the digits in its middle)
inline constexpr float kTightTimesInset = 12.0F;  // tight: the times nearer the picture's sides
// Padded, between the visualizer and the band (as before the bar could move): the gaps from the
// visualizer to the bar, the bar to the times, the times to the band.
inline constexpr float kMiddleBarGap = 14.0F;
inline constexpr float kBarTimesGap = 8.0F;
inline constexpr float kTimesBandGap = 10.0F;
inline constexpr float kGridInset = 12.0F;           // above and below the grids, at least
inline constexpr float kMiddleGap = 24.0F;           // between a grid and the middle: as the margin
inline constexpr float kMiddleInset = 16.0F;         // the middle, from the room's top and bottom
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

// Layout C's rows: the visualizer, the band under it, and the seek bar with its times at the
// picture's top, between the two, or at its bottom.
// `ground`: where the band's backdrop goes - the band, and tight, the times beside it too: then they
// have no strip of their own, but lie over the band's backdrop. `room`: where the band's covers and
// middle lie - the ground short of the bar: tight, the times share their row with them, drawn over
// them (the user, 2026-12-24: "being less precious with" the times' row).
struct Rows {
  Box visualiser;
  Box bar;
  Box times;
  Box band;
  Box ground;
  Box room;
  TimesOn times_on = TimesOn::Strip;
};
[[nodiscard]] constexpr Rows rows_of(const BandShape& shape) noexcept {
  using namespace band;
  const bool tight = shape.bar_fit == BarFit::Tight;
  const float inset = tight ? 0.0F : kMargin;
  const float side = tight ? kTightTimesInset : kMargin;
  const float times = kTimesHeight * shape.times;
  const float bar_height = shape.bar_look == BarLook::Waveform ? kWaveHeight * shape.wave : kBarHeight;
  const auto across = [](float top, float bottom, float from_side) {
    return Box{.left = from_side, .top = top, .right = kCanvasWidth - from_side, .bottom = bottom};
  };
  // The band as tall as asked, and as the bar and the times leave it (`above`: what lies over it).
  const auto band_height = [&shape](float above) {
    return std::clamp(kBandHeight * shape.band, 0.0F, std::max(kCanvasHeight - above, 0.0F));
  };
  Rows rows;
  rows.times_on = tight ? TimesOn::Ground : TimesOn::Strip;
  switch (shape.bar_place) {
    case BarPlace::Top:
      rows.times_on = TimesOn::Strip;
      rows.bar = across(inset, inset + bar_height, inset);
      rows.times = across(rows.bar.bottom, rows.bar.bottom + times, side);
      rows.band = across(kCanvasHeight - band_height(rows.times.bottom), kCanvasHeight, 0.0F);
      rows.ground = rows.band;
      rows.room = rows.band;
      rows.visualiser = across(rows.times.bottom, rows.band.top, 0.0F);
      return rows;
    case BarPlace::Middle:
      rows.band = across(kCanvasHeight - band_height(tight ? times + bar_height
                                                           : kTimesBandGap + times + kBarTimesGap +
                                                                 bar_height + kMiddleBarGap),
                         kCanvasHeight, 0.0F);
      if (tight) {
        rows.times = across(rows.band.top - times, rows.band.top, side);
        rows.bar = across(rows.times.top - bar_height, rows.times.top, 0.0F);
        rows.ground = across(rows.times.top, rows.band.bottom, 0.0F);
        rows.room = rows.ground;
        rows.visualiser = across(0.0F, rows.bar.top, 0.0F);
      } else {
        rows.times = across(rows.band.top - kTimesBandGap - times, rows.band.top - kTimesBandGap, side);
        rows.bar = across(rows.times.top - kBarTimesGap - bar_height, rows.times.top - kBarTimesGap, inset);
        rows.ground = rows.band;
        rows.room = rows.band;
        rows.visualiser = across(0.0F, rows.bar.top - kMiddleBarGap, 0.0F);
      }
      return rows;
    case BarPlace::Bottom:
      break;
  }
  rows.bar = across(kCanvasHeight - inset - bar_height, kCanvasHeight - inset, inset);
  rows.times = across(rows.bar.top - times, rows.bar.top, side);
  rows.band = across(rows.times.top - band_height(kCanvasHeight - rows.times.top), rows.times.top, 0.0F);
  rows.ground = tight ? across(rows.band.top, kCanvasHeight, 0.0F) : rows.band;
  rows.room = tight ? across(rows.band.top, rows.bar.top, 0.0F) : rows.band;
  rows.visualiser = across(0.0F, rows.band.top, 0.0F);
  return rows;
}

// The grids' room: the band's, less the grid's inset above and below.
[[nodiscard]] constexpr Box grid_room(const Box& room) noexcept {
  return Box{.left = room.left,
             .top = room.top + band::kGridInset,
             .right = room.right,
             .bottom = room.bottom - band::kGridInset};
}

// A side cover's height as seen, of its slot's width (flat: 1).
[[nodiscard]] constexpr float seen_height(const BandShape& shape) noexcept {
  return shape.cases && shape.seen > 0.0F ? shape.seen : 1.0F;
}

// The visualizer's place in a layout.
[[nodiscard]] constexpr Box visualiser_area(const BandShape& shape) noexcept {
  if (shape.arrangement == Arrangement::Classic) {
    return band::kClassicVisualiser;
  }
  return rows_of(shape).visualiser;
}

// Every place of layout C for `shape` (an arrangement of Classic is taken as C2).
[[nodiscard]] constexpr BandGeometry band_geometry(const BandShape& shape) noexcept {
  using namespace band;
  BandGeometry geometry;
  const std::uint32_t columns = std::min(shape.columns, kMostColumns);
  const std::uint32_t rows = std::clamp(shape.rows, 1U, kMostRows);
  const Rows placed = rows_of(shape);
  geometry.visualiser = placed.visualiser;
  geometry.bar = placed.bar;
  geometry.times = placed.times;
  geometry.band = placed.band;
  geometry.ground = placed.ground;
  geometry.room = placed.room;
  geometry.times_on = placed.times_on;

  // The grids: cells as large as the rows allow, then the size's share of that, whatever the columns
  // (the user, 2026-12-23: from 7 columns the cases were "too narrow for the artwork and spine to
  // shine"). A column is a cell and its space wide, the space half on each side - overlapped, the
  // columns after the outermost come nearer by the overlap's share of that; what the covers leave is
  // the middle's. Columns that would leave the middle too narrow run on past the picture's sides, cut
  // there; those wholly past them are not laid out (nor their covers read). Jewel cases: the cells as
  // tall as the rows allow, as the cases are seen, and as wide as such a case; the lowest row standing
  // on the room's floor.
  float grid_width = 0.0F;
  if (columns != 0) {
    const auto row_count = static_cast<float>(rows);
    const auto column_count = static_cast<float>(columns);
    constexpr float kPercent = 100.0F;
    const float across = static_cast<float>(std::min(shape.across, kMostSpacing)) / kPercent;
    const float down = static_cast<float>(std::min(shape.down, kMostSpacing)) / kPercent;
    const float size = static_cast<float>(std::clamp(shape.size, kLeastSize, kMostSize)) / kPercent;
    const float kept =
        shape.shelf > 0.0F
            ? shape.shelf
            : 1.0F - (static_cast<float>(std::min<std::uint32_t>(shape.overlap, kMostOverlap)) / kPercent);
    const float seen = seen_height(shape);
    const Box room = grid_room(geometry.room);
    const float tallest = room.height();
    const float by_rows = tallest / (row_count + ((row_count - 1.0F) * down));
    const bool split = shape.arrangement != Arrangement::Over && shape.place == CoverPlace::Middle;
    const float least = split ? kLeastSplitMiddle : kLeastMiddle;
    const float side_room = (kCanvasWidth - (2.0F * kMargin) - (2.0F * kMiddleGap) - least) / 2.0F;
    const float columns_wide = (1.0F + across) * (1.0F + ((column_count - 1.0F) * kept));  // in cells
    const float high = by_rows * size;                                                     // a slot's height
    geometry.cell = high / seen;
    geometry.pitch = geometry.cell * (1.0F + across) * kept;
    const float whole_width = geometry.cell * columns_wide;
    geometry.clipped = whole_width > side_room;
    grid_width = std::min(whole_width, side_room);  // on this side of the middle (the rest: past the side)
    const float row_pitch = high * (1.0F + down);
    const float grid_height = high + ((row_count - 1.0F) * row_pitch);
    const float grid_top = shape.cases ? room.bottom - grid_height  // (standing on the room's floor)
                                       : room.top + ((room.height() - grid_height) / 2.0F);
    const float beside = (geometry.cell * across) / 2.0F;  // the square, centered in its column
    const float pitch = geometry.pitch;
    // The history's grid ends at the middle's gap, the next's begins there; each runs outward.
    const float history_start = kMargin + grid_width - whole_width;
    const float next_left = kCanvasWidth - kMargin - grid_width;
    // The columns reaching into the picture: the nearest first, so the count of them.
    std::uint32_t reaching = 0;
    while (reaching < columns && history_start +
                                         ((column_count - 1.0F - static_cast<float>(reaching)) * pitch) +
                                         beside + geometry.cell >
                                     0.0F) {
      ++reaching;
    }
    geometry.slots = reaching * rows;
    geometry.rows = rows;
    for (std::uint32_t slot = 0; slot < geometry.slots; ++slot) {
      const std::uint32_t column_out = slot / rows;  // columns away from the middle
      const auto outward = static_cast<float>(column_out);
      const float top = grid_top + (static_cast<float>(slot % rows) * row_pitch);
      const float history_left = history_start + ((column_count - 1.0F - outward) * pitch) + beside;
      const float next_square = next_left + (outward * pitch) + beside;
      geometry.history.at(slot) =
          Box{.left = history_left, .top = top, .right = history_left + geometry.cell, .bottom = top + high};
      geometry.next.at(slot) =
          Box{.left = next_square, .top = top, .right = next_square + geometry.cell, .bottom = top + high};
    }
  }
  geometry.middle = Box{.left = kMargin + grid_width + kMiddleGap,
                        .top = geometry.room.top + kMiddleInset,
                        .right = kCanvasWidth - kMargin - grid_width - kMiddleGap,
                        .bottom = geometry.room.bottom - kMiddleInset};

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
