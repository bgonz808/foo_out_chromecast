// What a change of the layout (Render > Layout) needs of a picture that is running (the user,
// 2026-12-23: a full refresh for a slight change is "wasted redundant work"). Every field of
// LayoutChoice and of its CaseLook has its parts in the tables below, and the build fails if one has
// none: a field added to either needs a line here. A change that needs neither another style nor
// another layout is taken in place by the running composer (CastComposer::retune): the covers stay on
// the card, and only the parts named are made again.
#pragma once

#include <array>
#include <cstdint>

#include "component/video/layout/layout_choice.h"
#include "core/meta/field_count.h"

namespace foc::layout {

// The parts of a running picture's layout a change reaches, each more work than drawing again.
using LayoutParts = std::uint32_t;
namespace part {
inline constexpr LayoutParts kNone = 0;
inline constexpr LayoutParts kDrawn = 1U << 0U;  // read as it draws: the picture drawn again
inline constexpr LayoutParts kPlaces =
    1U << 1U;  // where things lie: the grids, the visualizer, the cases' poses
inline constexpr LayoutParts kText = 1U << 2U;      // the text's fonts and sizes, made again
inline constexpr LayoutParts kLines = 1U << 3U;     // the lines shown: the track's text put together again
inline constexpr LayoutParts kInlays = 1U << 4U;    // the cases' inlays and spines drawn again
inline constexpr LayoutParts kCases = 1U << 5U;     // the cases' measures: their meshes made again
inline constexpr LayoutParts kBandText = 1U << 6U;  // the releases' own text read again (the spines' scripts)
inline constexpr LayoutParts kCurrent = 1U << 7U;   // the current cover given again (drawn flat or as a case)
inline constexpr LayoutParts kStyle = 1U << 8U;     // the covers drawn another way: another style
inline constexpr LayoutParts kWhole = 1U << 9U;     // another layout altogether: the composer made again
// The band's shape (band_grid.h's BandShape): where the current cover, the band's ground and the bar lie -
// the current cover given again for its new place (its backdrop's light is the ground's).
inline constexpr LayoutParts kShape = 1U << 10U;
}  // namespace part

namespace layout_table {

template <typename Of>
struct Entry {
  LayoutParts parts;
  bool (*changed)(const Of&, const Of&);
};

// Whether the field `Member` differs.
template <auto Member>
[[nodiscard]] bool layout_differs(const LayoutChoice& was, const LayoutChoice& now) noexcept {
  return !(was.*Member == now.*Member);
}
template <auto Member>
[[nodiscard]] bool case_differs(const CaseLook& was, const CaseLook& now) noexcept {
  return !(was.*Member == now.*Member);
}

using part::kBandText;
using part::kCases;
using part::kCurrent;
using part::kDrawn;
using part::kInlays;
using part::kLines;
using part::kNone;
using part::kPlaces;
using part::kShape;
using part::kStyle;
using part::kText;
using part::kWhole;

// One line a field, in CaseLook's order.
inline constexpr std::array<Entry<CaseLook>, 10> kCase{{
    {.parts = kCases | kInlays | kPlaces | kDrawn, .changed = &case_differs<&CaseLook::thickness>},
    {.parts = kPlaces | kDrawn, .changed = &case_differs<&CaseLook::tilt>},
    {.parts = kDrawn, .changed = &case_differs<&CaseLook::gloss>},
    {.parts = kPlaces | kDrawn, .changed = &case_differs<&CaseLook::liveliness>},  // how far they move
    {.parts = kDrawn, .changed = &case_differs<&CaseLook::visual_light>},
    {.parts = kInlays | kDrawn, .changed = &case_differs<&CaseLook::spine_reads>},
    {.parts = kInlays | kDrawn, .changed = &case_differs<&CaseLook::spine_ground>},
    {.parts = kDrawn, .changed = &case_differs<&CaseLook::tray>},
    {.parts = kBandText | kPlaces | kDrawn,
     .changed = &case_differs<&CaseLook::face_out>},  // (its condition read, or no more)
    {.parts = kDrawn, .changed = &case_differs<&CaseLook::shadow_scale>},
}};

// One line a field, in LayoutChoice's order.
inline constexpr std::array<Entry<LayoutChoice>, 35> kLayout{{
    {.parts = kNone, .changed = &layout_differs<&LayoutChoice::cases_look>},  // (its own, kCase)
    {.parts = kWhole, .changed = &layout_differs<&LayoutChoice::timeline>},
    {.parts = kShape | kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::text_over>},
    {.parts = kShape | kPlaces | kCurrent | kDrawn, .changed = &layout_differs<&LayoutChoice::place>},
    {.parts = kStyle, .changed = &layout_differs<&LayoutChoice::cases>},
    {.parts = kDrawn, .changed = &layout_differs<&LayoutChoice::colour>},
    {.parts = kDrawn, .changed = &layout_differs<&LayoutChoice::edge>},
    {.parts = kDrawn, .changed = &layout_differs<&LayoutChoice::frost>},
    {.parts = kDrawn, .changed = &layout_differs<&LayoutChoice::contrast>},
    {.parts = kShape | kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::bar_place>},
    {.parts = kShape | kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::bar_fit>},
    {.parts = kShape | kPlaces | kDrawn,
     .changed = &layout_differs<&LayoutChoice::bar_look>},  // (the waveform's host)
    {.parts = kDrawn, .changed = &layout_differs<&LayoutChoice::bar_ground>},
    {.parts = kDrawn, .changed = &layout_differs<&LayoutChoice::accent>},
    {.parts = kDrawn, .changed = &layout_differs<&LayoutChoice::fill_edge>},
    {.parts = kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::askew>},
    {.parts = kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::perspective>},
    // (The picture's own kind - a layer over the visualizer, or all of it: another composer.)
    {.parts = kWhole, .changed = &layout_differs<&LayoutChoice::visual_place>},
    {.parts = kDrawn, .changed = &layout_differs<&LayoutChoice::ground>},
    {.parts = kShape | kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::band_height>},
    {.parts = kText | kDrawn, .changed = &layout_differs<&LayoutChoice::font>},
    {.parts = kText | kDrawn, .changed = &layout_differs<&LayoutChoice::ui_font>},
    {.parts = kShape | kText | kPlaces | kDrawn,
     .changed = &layout_differs<&LayoutChoice::text_sizes>},  // (the times')
    {.parts = kShape | kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::size>},
    {.parts = kShape | kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::across>},
    {.parts = kShape | kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::down>},
    {.parts = kLines | kDrawn, .changed = &layout_differs<&LayoutChoice::lines>},
    {.parts = kShape | kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::overlap>},
    {.parts = kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::scatter>},
    {.parts = kShape | kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::wave_height>},
    {.parts = kShape | kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::columns>},
    {.parts = kShape | kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::rows>},
    {.parts = kText | kDrawn, .changed = &layout_differs<&LayoutChoice::family>},
    {.parts = kBandText | kInlays | kDrawn, .changed = &layout_differs<&LayoutChoice::spine_scripts>},
    {.parts = kBandText | kPlaces | kDrawn, .changed = &layout_differs<&LayoutChoice::face_if>},
}};

}  // namespace layout_table

static_assert(meta::field_count<CaseLook>() == layout_table::kCase.size(),
              "a field of CaseLook has no parts: add its line to layout_scope.h");
static_assert(meta::field_count<LayoutChoice>() == layout_table::kLayout.size(),
              "a field of LayoutChoice has no parts: add its line to layout_scope.h");

// Every part a change from `before` to `after` reaches (kNone: they are the same).
[[nodiscard]] inline LayoutParts layout_parts(const LayoutChoice& before,
                                              const LayoutChoice& after) noexcept {
  LayoutParts parts = part::kNone;
  for (const layout_table::Entry<LayoutChoice>& entry : layout_table::kLayout) {
    if (entry.changed(before, after)) {
      parts |= entry.parts;
    }
  }
  for (const layout_table::Entry<CaseLook>& entry : layout_table::kCase) {
    if (entry.changed(before.cases_look, after.cases_look)) {
      parts |= entry.parts;
    }
  }
  return parts;
}

// Whether a running composer can take the change itself (else it is made again).
[[nodiscard]] constexpr bool in_place(LayoutParts parts) noexcept {
  return (parts & (part::kStyle | part::kWhole)) == 0;
}

}  // namespace foc::layout
