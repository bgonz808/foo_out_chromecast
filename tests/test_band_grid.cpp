// Layout C's places (core/video/layout/band_grid.h): the numbers of the default shape, the side
// covers' size and spacing, the grids mirrored either side, the middle kept wide enough, and the cover and
// text for every place in both arrangements.
#include <cmath>
#include <cstdint>

#include "core/video/layout/band_grid.h"
#include "testing.h"

namespace {

using foc::video::layout::Arrangement;
using foc::video::layout::band_geometry;
using foc::video::layout::BandGeometry;
using foc::video::layout::BandShape;
using foc::video::layout::Box;
using foc::video::layout::CoverPlace;
using foc::video::layout::kCanvasWidth;
using foc::video::layout::kLeastSize;
using foc::video::layout::kMostColumns;
using foc::video::layout::kMostRows;
using foc::video::layout::kMostSize;
using foc::video::layout::kMostSpacing;
using foc::video::layout::kUsualAcross;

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
  // Two rows and 6% of one between them, 12 units above and below: 344 / 2.06. A column: 1.1.
  constexpr float kCell = 344.0F / 2.06F;
  constexpr float kPitch = kCell * 1.1F;
  FOC_CHECK(near(band.cell, kCell) && !band.narrowed);
  FOC_CHECK(near(band.middle.left, 24.0F + (2.0F * kPitch) + 24.0F));
  FOC_CHECK(near(band.middle.right, kCanvasWidth - band.middle.left));
  // The nearest release: the column next to the middle, the top row; then down; then outward.
  const float outer = 24.0F + (kCell * 0.05F);
  FOC_CHECK(near(band.history.at(0).left, outer + kPitch) && near(band.history.at(0).top, 724.0F));
  FOC_CHECK(near(band.history.at(1).left, outer + kPitch) &&
            near(band.history.at(1).top, 724.0F + (kCell * 1.06F)));
  FOC_CHECK(near(band.history.at(2).left, outer) && near(band.history.at(2).top, 724.0F));
  FOC_CHECK(near(band.next.at(0).left, band.middle.right + 24.0F + (kCell * 0.05F)) &&
            near(band.next.at(2).left, band.next.at(0).left + kPitch));
  // C2, the cover left: a 300 square, the text after it.
  FOC_CHECK(near(band.cover.left, band.middle.left + 48.0F) && near(band.cover.width(), 300.0F) &&
            near(band.cover.height(), 300.0F));
  FOC_CHECK(near(band.text.left, band.cover.right + 36.0F) && band.text.right <= band.middle.right);
  FOC_CHECK(!band.split());
  // The visualizer and its bar: the same width.
  FOC_CHECK(near(band.visualiser.left, band.bar.left) && near(band.visualiser.right, band.bar.right));
  FOC_CHECK(band.bar.top >= band.visualiser.bottom && band.times.top >= band.bar.bottom &&
            band.band.top >= band.times.bottom);
}

// Either side of the middle the same, nothing over anything else or out of the band.
void check_grids(const BandShape& shape) {
  const std::uint32_t columns = shape.columns;
  const std::uint32_t rows = shape.rows;
  const BandGeometry band = band_geometry(shape);
  FOC_CHECK(band.slots == columns * rows);
  FOC_CHECK(band.middle.width() >= 640.0F - kNear);
  for (std::uint32_t slot = 0; slot < band.slots; ++slot) {
    const Box& before = band.history.at(slot);
    const Box& after = band.next.at(slot);
    FOC_CHECK(near(before.left, kCanvasWidth - after.right) && near(before.top, after.top));
    FOC_CHECK(inside(before, band.band) && inside(after, band.band));
    FOC_CHECK(before.left >= 24.0F - kNear);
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

FOC_TEST(band_size_is_a_share_of_the_largest_and_gives_the_middle_the_rest) {
  const BandGeometry full = band_geometry(BandShape{});
  const BandGeometry smaller = band_geometry(BandShape{.size = 70});
  FOC_CHECK(near(smaller.cell, full.cell * 0.7F));
  FOC_CHECK(smaller.middle.width() > full.middle.width());
  // Still centered in the band's height.
  FOC_CHECK(
      near(smaller.history.at(0).top - smaller.band.top, smaller.band.bottom - smaller.history.at(1).bottom));
}

FOC_TEST(band_nearer_slots_are_nearer_the_middle) {
  const BandGeometry band = band_geometry(BandShape{.columns = 3, .rows = 2});
  FOC_CHECK(band.history.at(0).left > band.history.at(2).left);
  FOC_CHECK(band.history.at(2).left > band.history.at(4).left);
  FOC_CHECK(band.next.at(0).left < band.next.at(2).left);
  FOC_CHECK(band.history.at(0).top < band.history.at(1).top);
}

FOC_TEST(band_more_columns_make_smaller_cells_not_a_narrow_middle) {
  const BandGeometry two = band_geometry(BandShape{.columns = 2, .rows = 1});
  const BandGeometry four = band_geometry(BandShape{.columns = 4, .rows = 1});
  FOC_CHECK(four.cell < two.cell && four.narrowed);
  FOC_CHECK(near(four.middle.width(), 640.0F) || four.middle.width() > 640.0F);
  const BandGeometry none = band_geometry(BandShape{.columns = 0});
  FOC_CHECK(none.slots == 0U && none.middle.width() > four.middle.width());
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
  const Box classic = foc::video::layout::visualiser_area(Arrangement::Classic);
  FOC_CHECK(near(classic.left, 60.0F) && near(classic.top, 60.0F) && near(classic.right, 1860.0F) &&
            near(classic.bottom, 700.0F));
  const Box over = foc::video::layout::visualiser_area(Arrangement::Over);
  FOC_CHECK(near(over.left, 24.0F) && near(over.right, 1896.0F) && near(over.bottom, 640.0F));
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
  FOC_CHECK(cover_pixels(fill, kAt1080) > square);
  FOC_CHECK(cover_pixels(fill, kAt2160) <= kMostCoverPixels);
  constexpr float kHuge = 100.0F;
  FOC_CHECK(cover_pixels(fill, kHuge) == kMostCoverPixels);
  FOC_CHECK(cover_pixels(classic, 0.0F) == 1);
}

}  // namespace
