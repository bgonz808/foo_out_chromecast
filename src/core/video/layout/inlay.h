// A jewel case's back inlay (layout C's 3D style): one texture of three panels side by side - the
// spine seen from the hinge's side, the back, the spine seen from the opening side - drawn once per
// release. Both spines carry the same text (album artist - album, label, catalog number), running
// down their length, so that it shows whichever way a case turns; the back a crude, blurred
// tracklist. The panels are as wide as what they cover on the case (jewel_case.h's inlay_panels:
// the mesh maps the same shares). Pure, unit tested.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/jewel_case.h"
#include "core/video/layout/spine.h"

namespace foc::video::layout {

inline constexpr std::size_t kInlayTracks = 16;

// A release's text for its inlay.
struct ReleaseText {
  std::wstring spine;  // album artist - album (either alone when the other is missing)
  std::wstring label;  // label - catalog number (either alone)
  // The spines' text: start, middle, end (spine.h), as the user's title formatting gives them.
  std::array<std::wstring, kSpineParts> spine_parts;
  std::array<std::wstring, kInlayTracks> tracks;  // "3  Title", in order
  std::uint32_t track_count = 0;
  // Its discs as its tracks' tags tell (case_thickness.h's discs_told, the most of them); 0: not
  // known. Its case's thickness follows.
  std::uint32_t discs = 0;
  // What the Shelf's Face out condition says of it (face_out.h's condition_true; none set: true).
  bool face_out = true;
  friend bool operator==(const ReleaseText&, const ReleaseText&) = default;
};

// What tells one release's text from another's (FNV-1a over it all, its discs too); never 0.
[[nodiscard]] std::uint64_t release_text_key(const ReleaseText& text) noexcept;

// Where everything goes on the inlay's texture, in its pixels.
struct InlayLayout {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  Box left_spine;  // the hinge side's
  Box back;
  Box right_spine;  // the opening side's
  // A spine's text, along its length from the top (x: along, y: across - as drawn turned a
  // quarter clockwise into a panel): the spine's own line from its start, the label's at its end.
  Box spine_text;
  Box label_text;
  float spine_size = 0.0F;  // the text's size (pixels)
  // The tracklist on the back: rows from the top of this box.
  Box tracklist;
  float row_height = 0.0F;
};

// For `shape` at `pixels_per_mm`, no side over `most_side` pixels (the scale lowered if need be).
[[nodiscard]] InlayLayout inlay_layout(const CaseShape& shape, float pixels_per_mm,
                                       std::uint32_t most_side) noexcept;

}  // namespace foc::video::layout
