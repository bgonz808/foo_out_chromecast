// How layout C's text meets the picture under it (Render > Layout > Text style): its color, the
// edge drawn around its letters, the frost behind each line and badge, and the contrast the frost
// aims at; its font and sizes (Render > Layout > Font). The frost is the picture blurred, then dimmed (or
// lightened, under black text), as little as brings that line or badge to its aim - none where it reads
// already (text_ground.h finds how much). The colors, the edges' and masks' shapes and the frost's limits are
// here, for the drawing and the finding alike. Sizes are 1080p pixels. Pure, unit tested.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "core/video/layout/contrast.h"
#include "core/video/layout/litany.h"

namespace foc::video::layout {

// White or black text; Auto: whichever needs less frost over this cover.
enum class TextColour : std::uint8_t { Auto, White, Black };

// Around the letters: a soft rim close to them, a drop shadow, a wider and softer one, a wide glow,
// a thin outline, or nothing. Dark around white text, light around black.
enum class TextEdge : std::uint8_t { Halo, Shadow, SoftShadow, Glow, Outline, None };

// Behind each line and badge, where it needs it: following its words, a card, a soft-edged card;
// none; or one panel behind all of the text, as the Timeline had before these choices.
enum class Frost : std::uint8_t { Hug, Card, Soft, Off, Panel };

// Strong: WCAG's 4.5:1, and 3:1 for the title (contrast.h: large text from a couch); Light: 3:1
// throughout, more of the cover left as it is.
enum class Contrast : std::uint8_t { Strong, Light };

// The font: the component's own (Segoe UI), one of foobar2000's (its user interface's: UiFont),
// or one picked. Its family only: each element keeps its own weight and size.
enum class FontSource : std::uint8_t { Plugin, Foobar, Custom };
inline constexpr std::wstring_view kPluginFont = L"Segoe UI";
enum class UiFont : std::uint8_t { Default, Tabs, Lists, Playlists, StatusBar, Console };
inline constexpr std::size_t kUiFonts = 6;

// The text's elements, each with a size of its own.
enum class TextElement : std::uint8_t { Title, Artist, Album, Track, Label, Badges, Times };
inline constexpr std::size_t kTextElements = 7;
// Their sizes as they were before they could be chosen (1080p pixels), and the sizes' limits.
inline constexpr std::array<std::uint8_t, kTextElements> kUsualTextSizes{50, 36, 30, 24, 24, 21, 24};
inline constexpr std::uint8_t kLeastTextSize = 12;
inline constexpr std::uint8_t kMostTextSize = 96;
inline constexpr std::uint8_t kTextSizeStep = 2;
// One size for all of them, percent of their own.
inline constexpr std::uint8_t kLeastTextScale = 60;
inline constexpr std::uint8_t kMostTextScale = 160;
inline constexpr std::uint8_t kTextScaleStep = 5;
inline constexpr std::uint8_t kWholeScale = 100;

struct TextSizes {
  std::array<std::uint8_t, kTextElements> sizes = kUsualTextSizes;  // each element's own
  std::uint8_t scale = kWholeScale;                                 // all of them
  friend bool operator==(const TextSizes&, const TextSizes&) = default;

  // An element's size as drawn (1080p pixels), and as a share of its usual size: the boxes,
  // pills and rows sized for the usual one grow and shrink with it.
  [[nodiscard]] constexpr float of(TextElement element) const noexcept {
    return static_cast<float>(sizes.at(static_cast<std::size_t>(element))) * static_cast<float>(scale) /
           static_cast<float>(kWholeScale);
  }
  [[nodiscard]] constexpr float share(TextElement element) const noexcept {
    return of(element) / static_cast<float>(kUsualTextSizes.at(static_cast<std::size_t>(element)));
  }
};

// The ratio a line is brought to (with the encoder's room): `large` for the title.
[[nodiscard]] constexpr double contrast_aim(Contrast contrast, bool large) noexcept {
  return aimed(contrast == Contrast::Light || large ? kReadableLarge : kReadable);
}

// One color set: the five lines' (by Line; the title brightest, the rest a step or two below - size
// and weight carry the order: gray text would need a far darker ground), the badges' text, the edge's
// color and strength, the frost's tint (neutral: black under white text, white under black) and a
// badge's fill where there is no frost.
struct TextColours {
  std::array<std::uint32_t, kTextLines> lines{};
  std::uint32_t badge = 0;
  std::uint32_t edge = 0;
  float edge_strength = 1.0F;
  std::uint32_t tint = 0;
  std::uint32_t badge_fill = 0;
};
inline constexpr TextColours kWhiteText{.lines = {0xF2F4F8, 0xE8EBF0, 0xE8EBF0, 0xDDE1E8, 0xDDE1E8},
                                        .badge = 0xE8EBF0,
                                        .edge = 0x000000,
                                        .edge_strength = 1.0F,
                                        .tint = 0x000000,
                                        .badge_fill = 0x000000};
inline constexpr TextColours kBlackText{.lines = {0x0E1014, 0x16191F, 0x16191F, 0x20242B, 0x20242B},
                                        .badge = 0x16191F,
                                        .edge = 0xF6F7FA,
                                        .edge_strength = 0.9F,
                                        .tint = 0xFFFFFF,
                                        .badge_fill = 0xFFFFFF};
inline constexpr float kBadgeFill = 0.35F;  // a badge's fill where there is no frost

// A shape made from letters: moved by (dx, dy), grown by `grow` pixels each way (the most of a square
// around each pixel), blurred (Gaussian, `sigma`; 0: not), its alpha times `gain` (then at most 1)
// and times `opacity`.
struct LetterShape {
  float dx = 0.0F;
  float dy = 0.0F;
  std::uint32_t grow = 0;
  float sigma = 0.0F;
  float gain = 1.0F;
  float opacity = 0.0F;
};

// The edges' shapes.
inline constexpr LetterShape kHaloShape{.grow = 1, .sigma = 1.7F, .gain = 3.0F, .opacity = 0.85F};
inline constexpr LetterShape kShadowShape{.dx = 2.0F, .dy = 2.0F, .opacity = 0.63F};
inline constexpr LetterShape kSoftShadowShape{
    .dx = 1.0F, .dy = 2.0F, .sigma = 3.0F, .gain = 1.7F, .opacity = 0.72F};
inline constexpr LetterShape kGlowShape{.grow = 6, .sigma = 11.0F, .gain = 1.5F, .opacity = 0.55F};
inline constexpr LetterShape kOutlineShape{.grow = 2, .sigma = 0.6F, .opacity = 0.85F};

// The edges (opacity 0: none).
[[nodiscard]] constexpr LetterShape edge_shape(TextEdge edge) noexcept {
  switch (edge) {
    case TextEdge::Halo:
      return kHaloShape;
    case TextEdge::Shadow:
      return kShadowShape;
    case TextEdge::SoftShadow:
      return kSoftShadowShape;
    case TextEdge::Glow:
      return kGlowShape;
    case TextEdge::Outline:
      return kOutlineShape;
    case TextEdge::None:
      break;
  }
  return {};
}

// The Hug frost's mask: the words grown and feathered.
inline constexpr LetterShape kHugMask{.grow = 6, .sigma = 7.0F, .gain = 1.5F, .opacity = 1.0F};
// A line's card: its letters' box widened so much each side and each end.
inline constexpr float kCardPadAcross = 12.0F;
inline constexpr float kCardPadDown = 4.0F;
inline constexpr float kCardRadius = 10.0F;  // (at most half its height)
// The Soft card: the card grown, blurred and its alpha times a gain.
inline constexpr float kSoftCardGrow = 4.0F;
inline constexpr float kSoftCardSigma = 5.0F;
inline constexpr float kSoftCardGain = 1.15F;

// The frost's steps of blur (the first: none; the last: its most), its most dimming for a line and
// for a badge (a badge is its own small card), and how calm the frost makes what is around the
// letters before it dims at all (the fine detail of its lightness, x100: text_ground.h).
inline constexpr std::array<float, 5> kFrostBlurs{0.0F, 2.0F, 4.0F, 6.0F, 8.0F};
inline constexpr float kMostDim = 0.6F;
inline constexpr float kMostBadgeDim = 0.8F;
inline constexpr double kCalmEnough = 2.5;

}  // namespace foc::video::layout
