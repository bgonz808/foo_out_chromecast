// Layout C's places (core/video/layout/band_grid.h): the numbers of the default shape, the side
// covers' size and spacing, the grids mirrored either side, the middle kept wide enough, the cover and
// text for every place in both arrangements, and the seek bar at the bottom or the top.
#include <cmath>
#include <cstdint>

#include "core/video/layout/band_grid.h"
#include "testing.h"

namespace {

using foc::video::layout::Arrangement;
using foc::video::layout::band_geometry;
using foc::video::layout::BandGeometry;
using foc::video::layout::BandShape;
using foc::video::layout::BarFit;
using foc::video::layout::BarLook;
using foc::video::layout::BarPlace;
using foc::video::layout::Box;
using foc::video::layout::CoverPlace;
using foc::video::layout::kCanvasHeight;
using foc::video::layout::kCanvasWidth;
using foc::video::layout::kLeastSize;
using foc::video::layout::kMostColumns;
using foc::video::layout::kMostRows;
using foc::video::layout::kMostSize;
using foc::video::layout::kMostSpacing;
using foc::video::layout::kUsualAcross;
using foc::video::layout::TimesOn;

constexpr float kNear = 0.01F;

bool near(float one, float other) {
  return std::fabs(one - other) < kNear;
}

bool inside(const Box& inner, const Box& outer) {
  return inner.left >= outer.left - kNear && inner.right <= outer.right + kNear &&
         inner.top >= outer.top - kNear && inner.bottom <= outer.bottom + kNear;
}

bool apart(const Box& one, const Box& other) {
  return one.right <= other.left + kNear || other.right <= one.left + kNear ||
         one.bottom <= other.top + kNear || other.bottom <= one.top + kNear;
}

FOC_TEST(band_default_shape) {
  const BandGeometry band = band_geometry(BandShape{});
  FOC_CHECK(band.slots == 4U);
  // Two rows and 6% of one between them, in the band and the times' row beside it (672 to the bar at
  // 1072), 12 units above and below: 376 / 2.06. A column: 1.1.
  constexpr float kCell = 376.0F / 2.06F;
  constexpr float kPitch = kCell * 1.1F;
  FOC_CHECK(near(band.cell, kCell) && !band.clipped);
  FOC_CHECK(near(band.middle.left, 24.0F + (2.0F * kPitch) + 24.0F));
  FOC_CHECK(near(band.middle.right, kCanvasWidth - band.middle.left));
  // The nearest release: the column next to the middle, the top row; then down; then outward.
  // (The band 368 high, over the times and the bar along the bottom: from 672.)
  FOC_CHECK(near(band.band.top, 672.0F) && near(band.band.height(), 368.0F));
  const float outer = 24.0F + (kCell * 0.05F);
  const float first_row = band.band.top + 12.0F;
  FOC_CHECK(near(band.history.at(0).left, outer + kPitch) && near(band.history.at(0).top, first_row));
  FOC_CHECK(near(band.history.at(1).left, outer + kPitch) &&
            near(band.history.at(1).top, first_row + (kCell * 1.06F)));
  FOC_CHECK(near(band.history.at(2).left, outer) && near(band.history.at(2).top, first_row));
  FOC_CHECK(near(band.next.at(0).left, band.middle.right + 24.0F + (kCell * 0.05F)) &&
            near(band.next.at(2).left, band.next.at(0).left + kPitch));
  // C2, the cover left: a 332 square (the middle 16 in from the room, the square 18 in from that), the
  // text after it.
  FOC_CHECK(near(band.middle.top, 688.0F) && near(band.middle.bottom, 1056.0F));
  FOC_CHECK(near(band.cover.left, band.middle.left + 48.0F) && near(band.cover.width(), 332.0F) &&
            near(band.cover.height(), 332.0F));
  FOC_CHECK(near(band.text.left, band.cover.right + 36.0F) && band.text.right <= band.middle.right);
  FOC_CHECK(!band.split());
  // The visualizer the whole width over the band; the times, then the bar, along the bottom.
  FOC_CHECK(near(band.visualiser.left, 0.0F) && near(band.visualiser.right, kCanvasWidth) &&
            near(band.visualiser.top, 0.0F) && near(band.visualiser.bottom, band.band.top));
  FOC_CHECK(band.times.top >= band.band.bottom && band.bar.top >= band.times.bottom);
}

// Each of the bar's places and fits: the rows in order, nothing over anything else (but tight, the
// times over what lies beside them), the canvas's whole height used; tight, the bar the whole width
// against the edge, the times nearer the sides; padded, inset by the margin.
// The rows in their order for the bar's place, top to bottom: visualizer, band, times, bar (Bottom);
// visualizer, bar, times, band (Middle); bar, times, visualizer, band (Top).
void check_order(const BandGeometry& band, BarPlace place, float inset) {
  if (place == BarPlace::Bottom) {
    FOC_CHECK(near(band.bar.bottom, kCanvasHeight - inset) && near(band.visualiser.top, 0.0F) &&
              near(band.visualiser.bottom, band.band.top));
    FOC_CHECK(band.times.top >= band.band.bottom - kNear && band.bar.top >= band.times.bottom);
  } else if (place == BarPlace::Middle) {
    FOC_CHECK(near(band.visualiser.top, 0.0F) && near(band.band.bottom, kCanvasHeight));
    FOC_CHECK(band.bar.top >= band.visualiser.bottom && band.times.top >= band.bar.bottom &&
              band.band.top >= band.times.bottom);
  } else {
    FOC_CHECK(near(band.bar.top, inset) && near(band.band.bottom, kCanvasHeight) &&
              near(band.visualiser.bottom, band.band.top));
    FOC_CHECK(band.times.top >= band.bar.bottom - kNear && band.visualiser.top >= band.times.bottom);
  }
}

FOC_TEST(band_the_seek_bar_at_the_bottom_middle_or_top) {
  for (const BarPlace place : {BarPlace::Bottom, BarPlace::Middle, BarPlace::Top}) {
    for (const BarFit fit : {BarFit::Tight, BarFit::Padded}) {
      const BandShape shape{.bar_place = place, .bar_fit = fit};
      const BandGeometry band = band_geometry(shape);
      const bool tight = fit == BarFit::Tight;
      const float inset = tight ? 0.0F : 24.0F;
      const float side = tight ? 12.0F : 24.0F;
      FOC_CHECK((band.times_on == TimesOn::Ground) == (tight && place != BarPlace::Top));
      FOC_CHECK(near(band.bar.left, inset) && near(band.bar.right, kCanvasWidth - inset) &&
                near(band.bar.height(), 8.0F));
      FOC_CHECK(near(band.times.left, side) && near(band.times.right, kCanvasWidth - side));
      FOC_CHECK(near(band.band.height(), 368.0F) && near(band.visualiser.left, 0.0F) &&
                near(band.visualiser.right, kCanvasWidth));
      FOC_CHECK(inside(band.band, band.ground) && near(band.ground.left, 0.0F) &&
                near(band.ground.right, kCanvasWidth));
      check_order(band, place, inset);
      // Tight beside the band: the times on its backdrop; else on their own strip. Never over the
      // visualizer (one on the graphics card is set into its place after the layout is drawn).
      FOC_CHECK(inside(band.times, band.ground) == (band.times_on == TimesOn::Ground));
      FOC_CHECK(apart(band.bar, band.times) && apart(band.times, band.band) && apart(band.bar, band.band) &&
                apart(band.bar, band.visualiser) && apart(band.times, band.visualiser));
      const Box area = foc::video::layout::visualiser_area(shape);
      FOC_CHECK(near(area.top, band.visualiser.top) && near(area.bottom, band.visualiser.bottom));
      // Larger times: their row grows, the band keeps its height, the visualizer gives way.
      BandShape larger = shape;
      larger.times = 1.5F;
      const BandGeometry grown = band_geometry(larger);
      FOC_CHECK(near(grown.times.height(), 48.0F) && near(grown.band.height(), 368.0F) &&
                near(grown.visualiser.height(), band.visualiser.height() - 16.0F));
      // The covers' grids and the middle in the band's room, wherever it is: the band, and tight, the
      // times' row beside it.
      FOC_CHECK(inside(band.band, band.room) && inside(band.room, band.ground));
      FOC_CHECK(inside(band.middle, band.room) && inside(band.history.at(0), band.room));
      FOC_CHECK(inside(band.times, band.room) == (band.times_on == TimesOn::Ground));
    }
  }
  // Padded in the middle: the rows as they were before the bar could move.
  const BandGeometry before =
      band_geometry(BandShape{.bar_place = BarPlace::Middle, .bar_fit = BarFit::Padded});
  FOC_CHECK(near(before.visualiser.bottom, 640.0F) && near(before.bar.top, 654.0F) &&
            near(before.bar.bottom, 662.0F) && near(before.times.top, 670.0F) &&
            near(before.times.bottom, 702.0F) && near(before.band.top, 712.0F));
}

// A waveform for the seek bar: a taller strip in the bar's place (its height a share of the usual), the
// band as tall as ever, the visualizer giving way; nothing overlaps, wherever the bar is.
FOC_TEST(band_a_waveform_bar_is_a_taller_strip) {
  for (const BarPlace place : {BarPlace::Bottom, BarPlace::Middle, BarPlace::Top}) {
    for (const BarFit fit : {BarFit::Tight, BarFit::Padded}) {
      const BandShape drawn{.bar_place = place, .bar_fit = fit};
      for (const float wave : {0.5F, 1.0F, 2.0F}) {
        const BandShape shape{
            .bar_place = place, .bar_fit = fit, .bar_look = BarLook::Waveform, .wave = wave};
        const BandGeometry bar = band_geometry(drawn);
        const BandGeometry strip = band_geometry(shape);
        const float height = foc::video::layout::band::kWaveHeight * wave;
        FOC_CHECK(near(strip.bar.height(), height) && near(strip.bar.width(), bar.bar.width()));
        FOC_CHECK(near(strip.band.height(), 368.0F) &&
                  near(strip.visualiser.height(), bar.visualiser.height() - (height - 8.0F)));
        FOC_CHECK(apart(strip.bar, strip.times) && apart(strip.bar, strip.band) &&
                  apart(strip.bar, strip.visualiser));
      }
    }
  }
}

// Either side of the middle the same, nothing over anything else or out of the band's room.
void check_grids(const BandShape& shape) {
  const std::uint32_t columns = shape.columns;
  const std::uint32_t rows = shape.rows;
  const BandGeometry band = band_geometry(shape);
  // Every column that reaches into the picture, the nearest at least; all of them unless cut.
  FOC_CHECK(band.slots <= columns * rows && band.slots % rows == 0U);
  FOC_CHECK(band.clipped ? band.slots >= rows : band.slots == columns * rows);
  FOC_CHECK(band.middle.width() >= 640.0F - kNear);
  for (std::uint32_t slot = 0; slot < band.slots; ++slot) {
    const Box& before = band.history.at(slot);
    const Box& after = band.next.at(slot);
    FOC_CHECK(near(before.left, kCanvasWidth - after.right) && near(before.top, after.top));
    FOC_CHECK(before.top >= band.room.top - kNear && before.bottom <= band.room.bottom + kNear);
    FOC_CHECK(before.right > 0.0F && after.left < kCanvasWidth);  // (in the picture, if cut)
    if (!band.clipped) {
      FOC_CHECK(inside(before, band.room) && inside(after, band.room));
      FOC_CHECK(before.left >= 24.0F - kNear);
    }
    FOC_CHECK(apart(before, band.middle) && apart(after, band.middle));
    FOC_CHECK(near(before.width(), before.height()));
    for (std::uint32_t other = slot + 1; other < band.slots; ++other) {
      FOC_CHECK(apart(before, band.history.at(other)) && apart(after, band.next.at(other)));
    }
  }
}

FOC_TEST(band_grids_are_mirrored_and_stay_in_the_band) {
  for (std::uint32_t columns = 0; columns <= kMostColumns; ++columns) {
    for (std::uint32_t rows = 1; rows <= kMostRows; ++rows) {
      for (const std::uint32_t size : {kLeastSize, kMostSize}) {
        for (const std::uint32_t spacing : {0U, kUsualAcross, kMostSpacing}) {
          check_grids(
              BandShape{.columns = columns, .rows = rows, .size = size, .across = spacing, .down = spacing});
        }
      }
    }
  }
}

FOC_TEST(band_spacing_is_a_share_of_a_cover_and_each_way_its_own) {
  const BandGeometry touching = band_geometry(BandShape{.across = 0, .down = 0});
  FOC_CHECK(near(touching.history.at(1).top, touching.history.at(0).bottom));
  FOC_CHECK(near(touching.history.at(2).right, touching.history.at(0).left));
  const BandGeometry spaced = band_geometry(BandShape{.across = 40, .down = 20});
  FOC_CHECK(near(spaced.history.at(1).top - spaced.history.at(0).bottom, spaced.cell * 0.2F));
  FOC_CHECK(near(spaced.history.at(0).left - spaced.history.at(2).right, spaced.cell * 0.4F));
  // Two rows hold the size: more across takes from the middle, and the covers stay as they are.
  const BandGeometry wider = band_geometry(BandShape{.across = 60, .down = 20});
  FOC_CHECK(near(wider.cell, spaced.cell) && wider.middle.width() < spaced.middle.width());
  // Out of range: as the nearest in it.
  const BandGeometry most = band_geometry(BandShape{.across = 1000, .down = 1000});
  const BandGeometry kept = band_geometry(BandShape{.across = kMostSpacing, .down = kMostSpacing});
  FOC_CHECK(near(most.cell, kept.cell) && near(most.middle.left, kept.middle.left));
}

// Overlapped: the columns after the outermost come nearer by its share of a column's pitch - every
// cover still in its side's room, the nearest nearest the middle, and the cells grown where the
// columns held them back.
FOC_TEST(band_overlap_takes_a_share_of_the_pitch) {
  const BandShape apart_shape{.columns = 4, .rows = 1};
  const BandGeometry side_by_side = band_geometry(apart_shape);
  FOC_CHECK(near(side_by_side.pitch, side_by_side.cell * 1.1F));
  for (const std::uint32_t overlap : {25U, 50U, 90U}) {
    BandShape shape = apart_shape;
    shape.overlap = overlap;
    const BandGeometry stacked = band_geometry(shape);
    const float kept = 1.0F - (static_cast<float>(overlap) / 100.0F);
    FOC_CHECK(near(stacked.pitch, stacked.cell * 1.1F * kept));
    FOC_CHECK(stacked.cell >= side_by_side.cell - kNear);
    FOC_CHECK(stacked.middle.width() >= 640.0F - kNear);
    for (std::uint32_t slot = 0; slot + 1 < stacked.slots; ++slot) {
      // (One row: each slot a column further out.)
      FOC_CHECK(near(stacked.history.at(slot).left - stacked.history.at(slot + 1).left, stacked.pitch));
      FOC_CHECK(near(stacked.next.at(slot + 1).left - stacked.next.at(slot).left, stacked.pitch));
    }
    const Box& nearest = stacked.history.at(0);
    FOC_CHECK(nearest.right <= stacked.middle.left - 24.0F + kNear);
    if (!stacked.clipped) {
      FOC_CHECK(stacked.history.at(stacked.slots - 1).left >= 24.0F - kNear);
      FOC_CHECK(stacked.next.at(stacked.slots - 1).right <= kCanvasWidth - 24.0F + kNear);
    }
  }
  // Over the most: taken as the most.
  BandShape over = apart_shape;
  over.overlap = 400;
  FOC_CHECK(near(band_geometry(over).pitch, band_geometry(over).cell * 1.1F * 0.1F));
}

FOC_TEST(band_size_is_a_share_of_the_largest_and_gives_the_middle_the_rest) {
  const BandGeometry full = band_geometry(BandShape{});
  const BandGeometry smaller = band_geometry(BandShape{.size = 70});
  FOC_CHECK(near(smaller.cell, full.cell * 0.7F));
  FOC_CHECK(smaller.middle.width() > full.middle.width());
  // Still centered in the room's height.
  FOC_CHECK(
      near(smaller.history.at(0).top - smaller.room.top, smaller.room.bottom - smaller.history.at(1).bottom));
}

FOC_TEST(band_nearer_slots_are_nearer_the_middle) {
  const BandGeometry band = band_geometry(BandShape{.columns = 3, .rows = 2});
  FOC_CHECK(band.history.at(0).left > band.history.at(2).left);
  FOC_CHECK(band.history.at(2).left > band.history.at(4).left);
  FOC_CHECK(band.next.at(0).left < band.next.at(2).left);
  FOC_CHECK(band.history.at(0).top < band.history.at(1).top);
}

FOC_TEST(band_more_columns_keep_the_cell_and_run_past_the_sides) {
  // A shelf: one row, 85% overlapped, no spaces. Four columns fit; ten run past the picture's sides.
  const BandShape shelf{.columns = 4, .rows = 1, .across = 0, .down = 0, .overlap = 85};
  BandShape wide = shelf;
  wide.columns = kMostColumns;
  const BandGeometry four = band_geometry(shelf);
  const BandGeometry ten = band_geometry(wide);
  FOC_CHECK(!four.clipped && ten.clipped);
  FOC_CHECK(near(ten.cell, four.cell));  // as large as the rows allow, whatever the columns
  FOC_CHECK(near(ten.middle.width(), 640.0F));
  // Every column reaches into the picture: the outermost cut at its side.
  FOC_CHECK(ten.slots == kMostColumns);
  FOC_CHECK(ten.history.at(kMostColumns - 1).left < 0.0F && ten.history.at(kMostColumns - 1).right > 0.0F);
  FOC_CHECK(ten.next.at(kMostColumns - 1).left < kCanvasWidth &&
            ten.next.at(kMostColumns - 1).right > kCanvasWidth);
  // Side by side, the columns wholly past the sides are not laid out: two of ten reach in.
  const BandGeometry apart = band_geometry(BandShape{.columns = kMostColumns, .rows = 1, .across = 0});
  FOC_CHECK(apart.clipped && apart.slots == 2U && near(apart.cell, four.cell));
  FOC_CHECK(apart.history.at(1).right > 0.0F && apart.history.at(1).left < 0.0F);
  // Two rows (cells of 183): four of the ten columns reach in, a column's two slots together.
  const BandGeometry two_rows = band_geometry(BandShape{.columns = kMostColumns, .rows = 2, .across = 0});
  FOC_CHECK(two_rows.slots == 8U && two_rows.history.at(7).right > 0.0F &&
            two_rows.history.at(7).left < 0.0F);
  const BandGeometry none = band_geometry(BandShape{.columns = 0});
  FOC_CHECK(none.slots == 0U && none.middle.width() > ten.middle.width());
}

FOC_TEST(band_covers_share_the_times_row) {
  // Tight, the covers and the middle lie in the band and the times' row beside it, the times drawn over
  // them: 672 to the bar at 1072, less the grid's 12 above and below - 684 to 1060.
  const BandShape flat{.columns = 6, .rows = 1, .across = 0, .down = 0, .overlap = 85};
  const BandGeometry squares = band_geometry(flat);
  FOC_CHECK(near(squares.room.top, 672.0F) && near(squares.room.bottom, 1072.0F) &&
            near(squares.bar.top, 1072.0F) && inside(squares.times, squares.room));
  FOC_CHECK(near(squares.middle.top, 688.0F) && near(squares.middle.bottom, 1056.0F));
  // Jewel cases seen 3% taller than their slot is wide (a shelf's, turned nearly spine on): the slots as
  // tall as the room allows, standing on its floor, and as wide as such a case.
  BandShape cases = flat;
  cases.cases = true;
  cases.seen = 1.03F;
  const BandGeometry fitted = band_geometry(cases);
  const Box& slot = fitted.history.at(0);
  FOC_CHECK(near(slot.top, 684.0F) && near(slot.bottom, 1060.0F));
  FOC_CHECK(near(fitted.cell, 376.0F / 1.03F) && near(slot.width(), fitted.cell));
  FOC_CHECK(near(fitted.pitch, fitted.cell * 0.15F) && near(fitted.next.at(0).height(), 376.0F));
  // Flat covers: squares centred in the room, whatever `seen` says.
  BandShape flat_seen = flat;
  flat_seen.seen = 1.5F;
  for (const BandShape& shape : {flat, flat_seen}) {
    const BandGeometry shelf = band_geometry(shape);
    FOC_CHECK(near(shelf.cell, 376.0F) && near(shelf.history.at(0).top, 684.0F) &&
              near(shelf.history.at(0).height(), 376.0F));
  }
  // Padded, the times on a strip of their own; the bar at the top: the band alone, 12 in.
  BandShape padded = cases;
  padded.bar_fit = BarFit::Padded;
  BandShape top = cases;
  top.bar_place = BarPlace::Top;
  for (const BandShape& shape : {padded, top}) {
    const BandGeometry band = band_geometry(shape);
    FOC_CHECK(near(band.room.top, band.band.top) && near(band.room.bottom, band.band.bottom));
    FOC_CHECK(near(band.history.at(0).top, band.band.top + 12.0F) &&
              near(band.history.at(0).bottom, band.band.bottom - 12.0F));
  }
  // The bar between the visualizer and the band, tight: the times' row above the band joins the room.
  BandShape middle = cases;
  middle.bar_place = BarPlace::Middle;
  const BandGeometry over = band_geometry(middle);
  FOC_CHECK(near(over.room.top, over.times.top) && near(over.room.bottom, kCanvasHeight) &&
            near(over.history.at(0).top, over.times.top + 12.0F));
  // Two rows, 6% apart: each slot as tall as its case is seen, the grid filling the room.
  BandShape two = cases;
  two.rows = 2;
  two.down = 6;
  const BandGeometry rows = band_geometry(two);
  const float high = 376.0F / 2.06F;
  FOC_CHECK(near(rows.history.at(0).top, 684.0F) && near(rows.history.at(0).height(), high));
  FOC_CHECK(near(rows.history.at(1).top, 684.0F + (high * 1.06F)) &&
            near(rows.history.at(1).bottom, 1060.0F));
  FOC_CHECK(near(rows.cell, high / 1.03F));
  // Smaller, still standing on the floor.
  BandShape half = cases;
  half.size = kLeastSize;
  const BandGeometry small = band_geometry(half);
  FOC_CHECK(near(small.history.at(0).bottom, 1060.0F) && near(small.history.at(0).height(), 188.0F));
}

FOC_TEST(band_every_place_keeps_cover_and_text_in_the_middle) {
  for (const Arrangement arrangement : {Arrangement::Beside, Arrangement::Over}) {
    for (const CoverPlace place :
         {CoverPlace::Left, CoverPlace::Middle, CoverPlace::Right, CoverPlace::Fill}) {
      const BandGeometry band = band_geometry(BandShape{.arrangement = arrangement, .place = place});
      FOC_CHECK(inside(band.cover, band.middle) && inside(band.text, band.middle));
      FOC_CHECK(band.text.width() > 0.0F);
      const bool beside = arrangement == Arrangement::Beside && place != CoverPlace::Fill;
      if (beside) {
        FOC_CHECK(apart(band.text, band.cover));  // C2: never over the cover
      } else {
        FOC_CHECK(!apart(band.text, band.cover));  // C3: over it
      }
      FOC_CHECK(band.split() == (beside && place == CoverPlace::Middle));
    }
  }
  const BandGeometry fill =
      band_geometry(BandShape{.arrangement = Arrangement::Over, .place = CoverPlace::Fill});
  FOC_CHECK(near(fill.cover.left, fill.middle.left) && near(fill.cover.right, fill.middle.right) &&
            near(fill.cover.top, fill.middle.top) && near(fill.cover.bottom, fill.middle.bottom));
  for (std::uint32_t columns = 0; columns <= kMostColumns; ++columns) {  // C2 centered: room for both columns
    const BandGeometry split =
        band_geometry(BandShape{.place = CoverPlace::Middle, .columns = columns, .rows = 1});
    FOC_CHECK(split.text.width() >= 340.0F && split.text_after.width() >= 340.0F);
  }
  const BandGeometry middle = band_geometry(BandShape{.place = CoverPlace::Middle});
  FOC_CHECK(near((middle.cover.left + middle.cover.right) / 2.0F, kCanvasWidth / 2.0F));
  FOC_CHECK(middle.text.right <= middle.cover.left && middle.text_after.left >= middle.cover.right);
  const BandGeometry right = band_geometry(BandShape{.place = CoverPlace::Right});
  FOC_CHECK(right.text.right <= right.cover.left);
}

FOC_TEST(band_a_picture_fills_a_box_by_its_middle) {
  const Box band{.left = 0.0F, .top = 712.0F, .right = 1920.0F, .bottom = 1080.0F};
  const Box square_in_band = foc::video::layout::fill_crop(band, 500.0F, 500.0F);
  FOC_CHECK(near(square_in_band.left, 0.0F) && near(square_in_band.right, 1.0F));
  FOC_CHECK(near(square_in_band.top, (1.0F - (368.0F / 1920.0F)) / 2.0F));
  FOC_CHECK(near(square_in_band.bottom - square_in_band.top, 368.0F / 1920.0F));
  const Box square{.left = 0.0F, .top = 0.0F, .right = 300.0F, .bottom = 300.0F};
  const Box wide = foc::video::layout::fill_crop(square, 600.0F, 300.0F);
  FOC_CHECK(near(wide.left, 0.25F) && near(wide.right, 0.75F) && near(wide.top, 0.0F) &&
            near(wide.bottom, 1.0F));
  const Box unknown = foc::video::layout::fill_crop(square, 0.0F, 300.0F);
  FOC_CHECK(near(unknown.left, 0.0F) && near(unknown.right, 1.0F));
}

FOC_TEST(band_the_classic_visualiser_place_is_todays) {
  const Box classic = foc::video::layout::visualiser_area(BandShape{.arrangement = Arrangement::Classic});
  FOC_CHECK(near(classic.left, 60.0F) && near(classic.top, 60.0F) && near(classic.right, 1860.0F) &&
            near(classic.bottom, 700.0F));
  const Box over = foc::video::layout::visualiser_area(BandShape{.arrangement = Arrangement::Over});
  FOC_CHECK(near(over.left, 0.0F) && near(over.right, 1920.0F) && near(over.bottom, 672.0F));
}

FOC_TEST(band_the_current_cover_is_decoded_as_large_as_it_is_shown) {
  using foc::video::layout::cover_pixels;
  using foc::video::layout::kMostCoverPixels;
  constexpr float kAt1080 = 1.0F;
  constexpr float kAt2160 = 2.0F;
  // Now playing: its 240-unit square.
  const BandShape classic{.arrangement = Arrangement::Classic};
  FOC_CHECK(cover_pixels(classic, kAt1080) == 240);
  FOC_CHECK(cover_pixels(classic, kAt2160) == 480);
  // The Timeline with its cover left of the text: its square, twice as many pixels at 2160p.
  const BandShape beside{.arrangement = Arrangement::Beside, .place = CoverPlace::Left};
  const std::uint32_t square = cover_pixels(beside, kAt1080);
  FOC_CHECK(square > 240 && square < 400);
  FOC_CHECK(cover_pixels(beside, kAt2160) >= (2 * square) - 1 && cover_pixels(beside, kAt2160) <= 2 * square);
  // At Fill: the middle's width, wider than the square; at most kMostCoverPixels.
  const BandShape fill{.arrangement = Arrangement::Over, .place = CoverPlace::Fill};
  const std::uint32_t wide = cover_pixels(fill, kAt1080);
  FOC_CHECK(wide > square);
  FOC_CHECK(cover_pixels(fill, kAt2160) >= (2 * wide) - 1 && cover_pixels(fill, kAt2160) <= 2 * wide);
  constexpr float kHuge = 100.0F;
  FOC_CHECK(cover_pixels(fill, kHuge) == kMostCoverPixels);
  FOC_CHECK(cover_pixels(classic, 0.0F) == 1);
}

}  // namespace
