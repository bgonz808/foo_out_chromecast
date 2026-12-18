// How much frost each line and badge of layout C's text needs (text_look.h), from what lies under
// the text as drawn: per part, the least of the frost's blurs that calms what is around its letters,
// then the least dimming (lightening, under black text) that brings the pixels touching its letters
// to the contrast aimed at - the worst tenth of them, its edge drawn - within the frost's limits;
// none where it reads already. For Auto, white or black text: the one with fewer parts short of
// their aim, then the one that changes less of the picture. Pure, unit tested.
//
// Its inputs are planes the card made (the drawing: component/video/layout/text_layer.h), all of one
// size in 1080p pixels: the ground as drawn and blurred by each of kFrostBlurs, the letters' coverage
// and the chosen edge's alpha (round the lines' letters and the badges' alike).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "core/video/layout/litany.h"
#include "core/video/layout/text_look.h"

namespace foc::video::layout {

inline constexpr std::size_t kMostParts = kTextLines + kBadges;
inline constexpr std::uint8_t kBadgePart = 0xFF;  // TextPart::line of a badge

// A box of whole pixels of the planes.
struct PixelBox {
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;
};

// One line or badge: its card, and its line (by Line; kBadgePart for a badge).
struct TextPart {
  PixelBox card;
  std::uint8_t line = 0;
};

// The planes, rows of `stride` bytes (BGRA: premultiplied, opaque; alpha planes: 0-255).
struct GroundPlanes {
  std::array<std::span<const std::byte>, kFrostBlurs.size()> grounds;  // by blur step
  std::span<const std::uint8_t> letters;
  std::span<const std::uint8_t> edge;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t ground_stride = 0;
  std::uint32_t alpha_stride = 0;
};

// A part's frost: its blur step (kFrostBlurs), its dimming toward the tint, whether it reaches its aim.
struct PartFrost {
  std::uint8_t blur = 0;
  float dim = 0.0F;
  bool reaches = true;
};

struct GroundChoice {
  bool black = false;  // black text (kBlackText); else white
  std::array<PartFrost, kMostParts> parts{};
  std::size_t short_count = 0;  // parts that fall short of their aim even at the frost's limits
  double change = 0.0;          // how much of the picture the frost changes (pixels x dimming)
};

// What the finding needs and keeps between calls (room for the largest block's pixels, made once).
class GroundScratch {
 public:
  void fit(std::size_t pixels);
  std::vector<float> lightness;        // of a ground, then its fine detail
  std::vector<float> work;             // a blur's passes
  std::vector<float> dims;             // the least dimming of each pixel touching a part's letters
  std::vector<std::uint8_t> coverage;  // a part's own letters, in its card
  std::vector<std::uint8_t> touching;  // its letters grown by kTouching: what touches them
  std::vector<std::uint8_t> nearby;    // grown by kNear: where clutter is measured
  std::vector<std::uint8_t> passing;   // a grow's first pass
};

// How the parts' frost is found: the choices that bear on it.
struct GroundAsk {
  TextColour colour = TextColour::Auto;
  TextEdge edge = TextEdge::Halo;
  Contrast contrast = Contrast::Strong;
  bool frost = true;  // false: Off - the colors are still chosen, nothing is dimmed or blurred
  // Auto: the color this text shows already (Auto: none yet), kept unless the other is clearly
  // better - the same text's picture is drawn whole several times as its cover and band arrive,
  // and a near tie must not flip it back and forth.
  TextColour showing = TextColour::Auto;
};

[[nodiscard]] GroundChoice choose_ground(const GroundPlanes& planes, std::span<const TextPart> parts,
                                         const GroundAsk& ask, GroundScratch& scratch);

// The least dimming toward `tint` of a `ground` pixel (0xRRGGBB) with the edge's color laid over it
// at `edge_alpha` that gives `text` `aim` against it: 0 when it reads already, more than `most`
// when even that falls short. Blended as Direct2D blends an 8-bit target: on the sRGB values.
[[nodiscard]] float least_dim(std::uint32_t ground, std::uint32_t text, std::uint32_t tint,
                              std::uint32_t edge, float edge_alpha, double aim, float most) noexcept;

// The fine detail of the lightness near a part's letters over the ground blurred by step `blur`
// (x100: kCalmEnough and less is calm) - what its frost's blur calms.
[[nodiscard]] double clutter(const GroundPlanes& planes, const TextPart& part, std::size_t blur,
                             GroundScratch& scratch);

}  // namespace foc::video::layout
