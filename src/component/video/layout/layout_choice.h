// The cast picture's layout as chosen on Render > Layout: today's (Classic, the default) or
// layout C - its arrangement (C2: the text beside the current cover; C3: over it), the band's
// grids, the current cover's place, the litany's lines. Kept in foobar2000's configuration
// store; read where a picture's composer is made (any thread).
#pragma once

#include <cstdint>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/litany.h"

namespace foc::layout {

struct LayoutChoice {
  video::layout::Arrangement arrangement = video::layout::Arrangement::Classic;
  // Each arrangement keeps its own place: C2 the mockup's cover left of the text, C3 the
  // cover filling the middle.
  video::layout::CoverPlace beside_place = video::layout::CoverPlace::Left;
  video::layout::CoverPlace over_place = video::layout::CoverPlace::Fill;
  std::uint32_t columns = 2;
  std::uint32_t rows = 2;
  std::uint32_t lines = video::layout::kAllLines;  // a mask of video::layout::Line
  friend bool operator==(const LayoutChoice&, const LayoutChoice&) = default;

  [[nodiscard]] bool layout_c() const noexcept { return arrangement != video::layout::Arrangement::Classic; }
  // The place of the arrangement chosen.
  [[nodiscard]] video::layout::CoverPlace place() const noexcept {
    return arrangement == video::layout::Arrangement::Over ? over_place : beside_place;
  }
  [[nodiscard]] video::layout::BandShape shape() const noexcept {
    return video::layout::BandShape{
        .arrangement = arrangement, .place = place(), .columns = columns, .rows = rows};
  }
};

[[nodiscard]] LayoutChoice layout_choice();  // as kept
[[nodiscard]] LayoutChoice default_layout_choice() noexcept;
void save_layout_choice(const LayoutChoice& choice);

}  // namespace foc::layout
