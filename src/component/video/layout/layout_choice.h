// The cast picture's layout as chosen on Render > Layout: Now playing (the default: the cover and
// six lines under the visualizer) or the Timeline (layout C: the releases played before and to come
// along the bottom, the current cover and its text in the middle) - its grids, the current cover's
// place, the text beside it or over it, the lines; the side covers' size and spacing; and how the
// covers are drawn: Flat or as Cases
// (CD jewel cases: their thickness, tilt, gloss and motion). Kept in foobar2000's configuration
// store; read where a picture's composer is made (any thread).
#pragma once

#include <cstdint>
#include <span>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/case_motion.h"
#include "core/video/layout/litany.h"

namespace foc::layout {

// The jewel cases' own settings (the Cases style), with their ranges.
struct CaseLook {
  static constexpr std::uint32_t kLeastThickness = 44;  // tenths of a millimetre
  static constexpr std::uint32_t kMostThickness = 304;
  static constexpr std::uint32_t kThicknessStep = 10;
  static constexpr std::uint32_t kMostTilt = 40;  // degrees
  static constexpr std::uint32_t kTiltStep = 2;
  static constexpr std::uint32_t kGlossStep = 10;       // percent
  static constexpr std::uint32_t kRealThickness = 104;  // a real jewel case's 10.4 mm
  static constexpr std::uint32_t kSlightTilt = 20;
  static constexpr std::uint32_t kSomeGloss = 60;
  std::uint32_t thickness = kRealThickness;
  std::uint32_t tilt = kSlightTilt;
  std::uint32_t gloss = kSomeGloss;
  // Motion. Off until the encoder's cost of a moving band is measured (docs/video-backlog.md).
  video::layout::Liveliness liveliness = video::layout::Liveliness::Off;
  friend bool operator==(const CaseLook&, const CaseLook&) = default;
};

struct LayoutChoice {
  CaseLook cases_look;
  bool timeline = false;   // the Timeline; else Now playing
  bool text_over = false;  // the Timeline's text over the current cover; else beside it
  // Where the current cover is in the Timeline's middle (Fill: the text over it whatever
  // text_over says - core/video/layout/band_grid.h).
  video::layout::CoverPlace place = video::layout::CoverPlace::Left;
  // The covers as CD jewel cases; else flat.
  bool cases = false;
  // The side covers' size and the spaces between them, percent (band_grid.h). (Here, after the
  // one-byte members: 40 bytes in all - a multiple of 8, so the structs that carry it pad nothing on
  // x86 either.)
  std::uint16_t size = video::layout::kMostSize;
  std::uint16_t across = video::layout::kUsualAcross;
  std::uint16_t down = video::layout::kUsualDown;
  std::uint32_t columns = 2;
  std::uint32_t rows = 2;
  std::uint32_t lines = video::layout::kAllLines;  // a mask of video::layout::Line
  friend bool operator==(const LayoutChoice&, const LayoutChoice&) = default;

  [[nodiscard]] bool layout_c() const noexcept { return timeline; }
  // The geometry's arrangement (band_grid.h): Classic for Now playing; Beside or Over for the
  // Timeline, as its text is.
  [[nodiscard]] video::layout::Arrangement arrangement() const noexcept {
    if (!timeline) {
      return video::layout::Arrangement::Classic;
    }
    return text_over ? video::layout::Arrangement::Over : video::layout::Arrangement::Beside;
  }
  // The text over the cover: chosen, or the cover filling the middle.
  [[nodiscard]] bool text_on_cover() const noexcept {
    return text_over || place == video::layout::CoverPlace::Fill;
  }
  [[nodiscard]] video::layout::BandShape shape() const noexcept {
    return video::layout::BandShape{.arrangement = arrangement(),
                                    .place = place,
                                    .columns = columns,
                                    .rows = rows,
                                    .size = size,
                                    .across = across,
                                    .down = down};
  }
};
static_assert(sizeof(LayoutChoice) % 8 == 0);

[[nodiscard]] LayoutChoice layout_choice();  // as kept
[[nodiscard]] LayoutChoice default_layout_choice() noexcept;
void save_layout_choice(const LayoutChoice& choice);
// The configuration keys the layout is kept under: to be told when it changes (configStore's
// addNotify), wherever it was changed - Render > Layout, the preview's menu.
[[nodiscard]] std::span<const char* const> layout_keys() noexcept;

}  // namespace foc::layout
