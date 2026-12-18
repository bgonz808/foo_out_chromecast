// A jewel case's spine text and ground (layout C's 3D style): the text in three parts, as the
// user's title formatting gives them (Render > Layout > Spine text) - from the spine's start, in its
// middle, to its end - and where each goes along it; its ground wrapped round from the cover's
// edges (a book's jacket), or plain. Pure, unit tested.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "core/video/layout/band_grid.h"

namespace foc::video::layout {

inline constexpr std::size_t kSpineParts = 3;  // start, middle, end

// Which way a spine's text reads: top to bottom (as printed in the US, the UK, Japan), or bottom
// to top (much of continental Europe). Its start is where reading starts.
enum class SpineReads : std::uint8_t { Down, Up };
// A spine's ground: the cover's edge wrapped round onto it, or a plain dark one.
enum class SpineGround : std::uint8_t { Art, Plain };

// The parts' title formatting unless the user's own: the album artist from the start, the album in
// the middle, the label and its catalog number at the end - what most CD spines carry.
inline constexpr std::array<std::string_view, kSpineParts> kSpineScripts{
    "[%album artist%]", "[%album%]", "[$if2(%label%,%publisher%) - ][$if2(%catalognumber%,%catalog%)]"};

// Where a part goes along the spine, from its start (pixels): where it begins, how long it may be
// (0: none).
struct SpineSpan {
  float start = 0.0F;
  float room = 0.0F;
};
struct SpineSpans {
  std::array<SpineSpan, kSpineParts> parts{};
  float scale = 1.0F;  // the text's size, times this
};

// The parts, `widths` long at their size (0: empty), along a spine `length` long, `gap` apart: the
// first from its start, the last to its end, the middle centred - moved aside from either it would
// meet. Too long together: all smaller, down to `least` of their size; then each cut to its share.
[[nodiscard]] SpineSpans spine_spans(const std::array<float, kSpineParts>& widths, float length, float gap,
                                     float least) noexcept;

// A part as formatted, its ends trimmed of spaces and separators (a script joining two fields with
// a dot or a dash leaves one where either is missing).
[[nodiscard]] std::wstring_view spine_trimmed(std::wstring_view text) noexcept;

// A cover's two edges as colors along its height (0xRRGGBB), each the average of a few of its
// columns: the left one for the hinge's spine, the right one for the opening's.
struct SpineArt {
  static constexpr std::size_t kSteps = 64;  // from the top
  std::array<std::uint32_t, kSteps> left{};
  std::array<std::uint32_t, kSteps> right{};
  bool known = false;
};

// From a cover's 32-bit pixels, blue first, `width` * 4 bytes a row; `crop`: its square (shares).
void make_spine_art(std::span<const std::byte> pixels, std::uint32_t width, std::uint32_t height,
                    const Box& crop, SpineArt& out) noexcept;
// Black text on `strip` (else white): whichever reads better where it reads worst.
[[nodiscard]] bool spine_ink_black(std::span<const std::uint32_t> strip) noexcept;
// The least alpha of a band of `scrim` behind `text` along `strip` that reads at `ratio` everywhere.
[[nodiscard]] float spine_scrim(std::span<const std::uint32_t> strip, std::uint32_t text, std::uint32_t scrim,
                                double ratio) noexcept;

}  // namespace foc::video::layout
