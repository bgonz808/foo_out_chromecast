// The cast picture's layout as chosen on Render > Layout: today's (Classic, the default) or
// layout C - its arrangement (C2: the text beside the current cover; C3: over it), the band's
// grids, the current cover's place, the litany's lines; and how the covers are drawn: flat (2D)
// or as jewel cases (3D: their thickness, tilt, gloss and liveliness). Kept in foobar2000's
// configuration store; read where a picture's composer is made (any thread).
#pragma once

#include <cstdint>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/case_motion.h"
#include "core/video/layout/litany.h"

namespace foc::layout {

// The jewel cases' own settings (the 3D style), with their ranges.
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
  // Off until the encoder's cost of a moving band is measured (docs/video-backlog.md).
  video::layout::Liveliness liveliness = video::layout::Liveliness::Off;
  friend bool operator==(const CaseLook&, const CaseLook&) = default;
};

struct LayoutChoice {
  CaseLook cases_look;
  video::layout::Arrangement arrangement = video::layout::Arrangement::Classic;
  // Each arrangement keeps its own place: C2 the mockup's cover left of the text, C3 the
  // cover filling the middle.
  video::layout::CoverPlace beside_place = video::layout::CoverPlace::Left;
  video::layout::CoverPlace over_place = video::layout::CoverPlace::Fill;
  // The 3D style: covers as jewel cases; else flat (2D). (With the one-byte members: no padding,
  // 32 bytes - a multiple of 8, so the structs that carry it pad nothing on x86 either.)
  bool cases = false;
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
