// The Timeline's text over the picture (core/video/layout/text_look.h): each line's and badge's own
// frost, the edge around the letters, and the letters - drawn with Direct2D's effects, on the card
// that draws the rest of the picture. How much frost each part needs is found once per change (a
// whole paint) from what lies under the text as drawn: the card renders the ground blurred by each
// of the frost's steps, the letters and the edge into small planes at 1080p scale, which are read
// back once and weighed (core/video/layout/text_ground.h); the band's paints between keep it.
#pragma once

#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "core/attributes.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/text_ground.h"
#include "core/video/layout/text_look.h"

namespace foc::layout {

class TextLayer {
 public:
  using Clock = std::chrono::steady_clock;

  // One line or badge, in DIPs: its laid-out text and where it is drawn; a line's card (its letters'
  // box widened: text_look.h) or a badge's pill; its line (Line), or kBadgePart.
  struct Part {
    IDWriteTextLayout* layout = nullptr;
    D2D1_POINT_2F origin{};
    video::layout::Box card;
    std::uint8_t line = 0;
  };
  struct Look {
    video::layout::TextColour colour = video::layout::TextColour::Auto;
    video::layout::TextEdge edge = video::layout::TextEdge::Halo;
    video::layout::Frost frost = video::layout::Frost::Hug;
    video::layout::Contrast contrast = video::layout::Contrast::Strong;
  };
  static constexpr float kBadgeRadius = 9.0F;
  static constexpr float kBadgeOutline = 2.0F;

  explicit TextLayer(const Look& look) noexcept : look_(look) {}

  // Whatever was made on a target is let go: a new target follows.
  void forget_target() noexcept;
  // New text, or its cover: Auto's color is chosen afresh (otherwise it is kept unless the other is
  // clearly better: text_ground.h).
  void choose_afresh() noexcept { showing_ = video::layout::TextColour::Auto; }
  // The parts drawn over what `canvas` holds so far, its transform scaling DIPs by `scale`; `find`:
  // their frost found anew (a whole paint), else as found last. `brush`: the caller's, any color.
  void paint(ID2D1DeviceContext& canvas, float scale, std::span<const Part> parts, std::uint32_t accent,
             bool find, ID2D1SolidColorBrush& brush);
  // The last finding: how long the card took (the planes drawn and read back, waiting for what came
  // before) and the weighing; how many parts got frost. Counted anew by each whole paint.
  struct Finding {
    Clock::duration read{};
    Clock::duration copied{};  // the planes copied out of the mapped memory
    Clock::duration weighed{};
    std::size_t frosted = 0;
    std::size_t parts = 0;
    std::uint32_t waited = 0;  // pictures between asking the card and reading
    bool black = false;
    bool afresh = false;  // Auto chose with none shown (new text or its cover), not kept one
    bool found = false;
    bool again = false;  // the same as the one before: not weighed again
  };
  [[nodiscard]] const Finding& finding() const noexcept FOC_LIFETIMEBOUND { return finding_; }
  // A finding is under way (the layout is drawn again until it is taken); one was taken since last asked.
  [[nodiscard]] bool finding_pending() const noexcept { return pending_.waiting; }
  [[nodiscard]] bool take_news() noexcept { return std::exchange(news_, false); }
  // The last paint's steps, by time (where its cost goes).
  struct Steps {
    Clock::duration copy{};    // the ground under the text copied
    Clock::duration record{};  // the letters and shapes recorded
    Clock::duration find{};    // the planes drawn and copied for the CPU
    Clock::duration take{};    // a finding read and weighed
    Clock::duration frost{};
    Clock::duration edges{};  // the pills and the edges
    Clock::duration letters{};
  };
  [[nodiscard]] const Steps& steps() const noexcept FOC_LIFETIMEBOUND { return steps_; }
  // The pixels the last paint could touch (its parts and as far as anything drawn for them reaches: the
  // frost's ground where frost was drawn, else their outlines and the letters' edge; within the target);
  // empty before one.
  [[nodiscard]] D2D1_RECT_U reach() const noexcept { return reach_; }

  using Effect = Microsoft::WRL::ComPtr<ID2D1Effect>;
  using Image = Microsoft::WRL::ComPtr<ID2D1Image>;
  // A shape made from letters (text_look.h's LetterShape) through `grow`, `blur`, `gain` and, given,
  // `colouring` (`colour` at `opacity`): the last one's output, or null if an effect could not be made.
  [[nodiscard]] static Image letter_shape(ID2D1DeviceContext& canvas, ID2D1Image* letters,
                                          const video::layout::LetterShape& shape, float scale,
                                          std::uint32_t colour, float opacity, Effect& grow, Effect& blur,
                                          Effect& gain, Effect* colouring);

 private:
  // The effects that make one part's frost and edge (made once per target, used every paint).
  struct PartEffects {
    Microsoft::WRL::ComPtr<ID2D1CommandList> letters;  // its letters, white (the canvas's pixels)
    Microsoft::WRL::ComPtr<ID2D1CommandList> shape;    // its card, soft card or pill, white
    Effect mask_grow;
    Effect mask_blur;
    Effect mask_gain;
    Effect dim;
    Effect frosted;  // the dimmed ground in the mask
    Effect edge_grow;
    Effect edge_blur;
    Effect edge_gain;
    Effect edge_colour;
    // The edge as last made (draw_edges), kept by the card: drawn again as it is while its letters
    // and its look stay the same (made again each picture, it cost the card more than the rest of
    // the text; the machine slowed down to its power limit, 2026-12-17).
    Image edge;
    const ID2D1CommandList* edge_of = nullptr;  // the letters it was made of
    std::uint64_t edge_key = 0;                 // and its look
  };
  // Each part's letters and frost shape as command lists, in the copied ground's pixels.
  [[nodiscard]] bool record(ID2D1DeviceContext& canvas, float scale, std::span<const Part> parts);
  // The target's pixels in `region` into ground_ (made again only when its size changes).
  [[nodiscard]] bool copy_ground(ID2D1DeviceContext& canvas, ID2D1Bitmap1& target, const D2D1_RECT_U& region);
  // The frost each part needs (and Auto's color): the planes drawn and copied for the CPU (find_frost),
  // then, kPaintsToWait paints later, read and weighed into found_ (take_frost).
  void find_frost(ID2D1DeviceContext& canvas, float scale, std::span<const Part> parts);
  void take_frost();
  void draw_planes(ID2D1DeviceContext& canvas, float scale, std::span<const Part> parts,
                   const video::layout::Box& solve, std::uint32_t width, std::uint32_t height);
  [[nodiscard]] bool fit_planes(ID2D1DeviceContext& canvas, std::uint32_t width, std::uint32_t height);
  // The copied ground blurred by step `blur`; a part's frost mask.
  [[nodiscard]] Image frost_source(ID2D1DeviceContext& canvas, std::size_t blur, float scale);
  [[nodiscard]] Image frost_mask(ID2D1DeviceContext& canvas, std::size_t at, bool badge, float scale);
  [[nodiscard]] std::size_t finding_frosted(std::size_t parts) const noexcept;
  // Where the canvas draws: the copied ground's corner (in pixels), and the canvas's own transform.
  struct Corner {
    D2D1_POINT_2F pixels{};
    D2D1_MATRIX_3X2_F kept{};
  };
  // paint's steps: the ground copied (and with `find`, the letters recorded and the frost found; true
  // if copied), each part's frost, the badges' pills, the edges.
  [[nodiscard]] bool take_ground(ID2D1DeviceContext& canvas, float scale, std::span<const Part> parts,
                                 bool copy, bool find, bool weigh);
  void draw_frost(ID2D1DeviceContext& canvas, float scale, std::span<const Part> parts,
                  const video::layout::TextColours& colours, D2D1_POINT_2F corner);
  static void draw_pills(ID2D1DeviceContext& canvas, std::span<const Part> parts,
                         const video::layout::TextColours& colours, std::uint32_t accent, bool filled,
                         ID2D1SolidColorBrush& brush);
  void draw_edges(ID2D1DeviceContext& canvas, float scale, std::span<const Part> parts,
                  const video::layout::TextColours& colours, const Corner& corner, bool effects,
                  ID2D1SolidColorBrush& brush);

  Look look_;
  video::layout::GroundChoice found_;
  std::uint64_t found_hash_ = 0;  // what it was found from (the ground, the letters, the cards)
  std::size_t found_parts_ = 0;
  bool known_ = false;                                                   // found_ holds this block's finding
  video::layout::TextColour showing_ = video::layout::TextColour::Auto;  // Auto's, for this text
  bool recorded_ = false;   // the parts' command lists hold this block's
  bool broken_ = false;     // a bitmap could not be made or read: the text without frost, until a new target
  D2D1_POINT_2U origin_{};  // the copied ground's place on the canvas (pixels)
  D2D1_RECT_U reach_{};     // reach()'s
  std::uint32_t plane_width_ = 0;  // the planes' room (each blur's cell, the alpha planes')
  std::uint32_t plane_height_ = 0;
  Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> white_;  // for recording (never changed)
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> ground_;         // the canvas's pixels under the block
  D2D1_SIZE_U ground_size_{};
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> planes_;  // the grounds, one cell per blur (a target)
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> alphas_;  // the letters, then the edge (a target)
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> planes_read_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> alphas_read_;
  Microsoft::WRL::ComPtr<ID2D1CommandList> plane_letters_;  // the lines' letters at 1080p scale
  std::array<Effect, video::layout::kFrostBlurs.size()> blurs_;
  Effect plane_grow_;
  Effect plane_blur_;
  Effect plane_gain_;
  Effect plane_colour_;
  std::array<PartEffects, video::layout::kMostParts> parts_;
  video::layout::GroundScratch scratch_;
  Finding finding_;
  // A finding under way: what take_frost needs of the paint that asked.
  struct Pending {
    std::array<video::layout::TextPart, video::layout::kMostParts> weighed{};
    std::size_t parts = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint64_t text = 0;  // the parts' text and places
    Clock::time_point started;
    Clock::duration drawn{};  // drawing the planes and asking for the copy
    std::uint32_t paints = 0;
    bool waiting = false;
  };
  static constexpr std::uint32_t kPaintsToWait = 2;
  Pending pending_;
  std::uint64_t found_text_ = 0;  // the text found_ is for
  bool news_ = false;             // a finding taken since take_news
  Steps steps_;
  std::vector<std::uint8_t> read_copy_;  // the planes, read back (as large as the planes have been)
};

// A few short texts with the look's edge and no frost: the seek bar's times, tight, over the band's
// backdrop. Each text's letters are recorded again only when it changes (its `key`, where it is, the
// canvas's scale or the edge); the edge's output is kept between, so drawing it again (the band drawn
// again under them) costs one image drawn.
class EdgedText {
 public:
  static constexpr std::size_t kMostTexts = 2;
  struct Text {
    IDWriteTextLayout* layout = nullptr;
    D2D1_POINT_2F origin{};  // in DIPs
    std::uint64_t key = 0;   // its words: another key, another text
  };
  void forget_target() noexcept;
  // The texts in `colour` with `edge` round them in `edge_colour`, over what `canvas` holds (its
  // transform scaling DIPs by `scale`). `brush`: the caller's, any color.
  void paint(ID2D1DeviceContext& canvas, float scale, std::span<const Text> texts,
             video::layout::TextEdge edge, std::uint32_t colour, std::uint32_t edge_colour,
             ID2D1SolidColorBrush& brush);

 private:
  struct Made {
    Microsoft::WRL::ComPtr<ID2D1CommandList> letters;  // white, in the canvas's pixels
    TextLayer::Effect grow;
    TextLayer::Effect blur;
    TextLayer::Effect gain;
    TextLayer::Effect colour;
    TextLayer::Image edge;
    std::uint64_t key = 0;  // what it was made from: the text, its place, the scale, the edge
  };
  Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> white_;
  std::array<Made, kMostTexts> made_;
};

}  // namespace foc::layout
