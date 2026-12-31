// Layout C (the user, 2026-12-07): the visualizer the picture's width; under it the band - the
// current cover blurred and darkened behind it all, the releases played before (left) and to come
// (right), the current cover, and the litany beside it (C2) or over it (C3), each line and badge
// with the frost and edge chosen (text_layer.h), or all on one panel shaped to its lines
// (scrim_shape.h), in the font and sizes chosen; the seek bar and the times along the picture's
// bottom or top. Drawn whole when the
// track, a cover, the band or the accent changes; the visualizer, the bar and the times alone as
// they change, as the classic layout's are; the band alone for every picture while its covers
// move (the 3D style's Liveliness). Where everything goes: core/video/layout/band_grid.h. The
// covers themselves are the style's (cover_style.h); the rest is drawn here, for every style.
#pragma once

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "component/video/compose/layout_painter.h"
#include "component/video/layout/band_worker.h"
#include "component/video/layout/cover_style.h"
#include "component/video/layout/layout_choice.h"
#include "component/video/layout/text_layer.h"
#include "core/attributes.h"
#include "core/video/layout/art_accent.h"
#include "core/video/layout/backdrop.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/litany.h"
#include "core/video/layout/scrim_shape.h"
#include "core/video/layout/shadow_scale.h"
#include "core/video/layout/text_look.h"

namespace foc::layout {

class LayoutC {
 public:
  using Clock = std::chrono::steady_clock;

  LayoutC(const LayoutChoice& choice, std::unique_ptr<CoverStyle> style);
  ~LayoutC() = default;
  LayoutC(const LayoutC&) = delete;
  LayoutC& operator=(const LayoutC&) = delete;
  LayoutC(LayoutC&&) = delete;
  LayoutC& operator=(LayoutC&&) = delete;

  // The text's own resources (made once). False if they cannot be made.
  [[nodiscard]] bool prepare_text();
  // Whatever was made on a target is let go: a new target follows.
  void forget_target();
  [[nodiscard]] D2D1_RECT_F visualiser_area() const noexcept;
  // The accent drawn (the seek bar, the badges' outlines): the cover's if chosen and it has one, else
  // foobar2000's.
  [[nodiscard]] std::uint32_t accent() const noexcept;

  // The current cover (and the band's backdrop made from it); empty pixels: none.
  void set_cover(ID2D1DeviceContext& target, const CoverPixels& cover);
  // The layout changed in place (layout_scope.h: neither the style nor the timeline): what it reads of
  // `choice` taken again, what it made from it let go, its style retuned at `scale` (canvas units to
  // pixels). The track's text, the band's releases and the covers on the card stay. False: the text
  // could not be set up again.
  [[nodiscard]] bool retune(ID2D1DeviceContext& target, const LayoutChoice& choice, float scale);
  // The track's text.
  void set_litany(const video::layout::Litany& litany);
  // The releases around the track; their covers go to the card (the plan's pixels may go after).
  void set_band(ID2D1DeviceContext& target, const BandPlan& plan);
  // Covers out of the band for a while are let go.
  void let_go_unused(Clock::time_point now) noexcept;
  // The band is drawn again for every picture (its covers move).
  // Its covers move, or a text's finding is under way (drawn again until it is taken).
  // The visualizer's picture now, lighting the band (cover_style.h VisualLight).
  void set_visual_light(const VisualLight& light) noexcept { style_->set_visual_light(light); }
  // Whether the band is drawn again with each new picture of the visualizer's (lit by it).
  [[nodiscard]] bool lit_by_visual() const noexcept { return style_->lit_by_visual(); }
  [[nodiscard]] bool moving() const noexcept {
    return style_->moving() || std::ranges::any_of(layers_, &TextLayer::finding_pending);
  }
  // The band's covers or middle reach into the times' box (tight, they share its row; a case seen tilted
  // overhangs the band): the times drawn again there, from the ground up, would cut them - the band is
  // drawn again after them.
  [[nodiscard]] bool band_reaches_times() const noexcept;

  // As Painter's (layout_painter.h): the whole picture, or one part of one painted whole before.
  void paint(ID2D1DeviceContext& canvas, const NowPlaying& now,
             const std::function<void(D2D1_RECT_F)>& visualiser);
  void paint_part(ID2D1DeviceContext& canvas, float scale, Painter::Part part, const NowPlaying& now,
                  const std::function<void(D2D1_RECT_F)>& visualiser);
  [[nodiscard]] int bar_pixels(const NowPlaying& now, float scale) const noexcept;
  // The seek bar's waveform (Bar style: Waveform): its picture, made at the bar's size in pixels, drawn
  // in the bar's place; null: the bar drawn. `key`: its background's color (0xRRGGBB), left out.
  void set_wave(ID2D1Bitmap1* wave, std::optional<std::uint32_t> key) noexcept {
    wave_ = wave;
    wave_key_ = key;
  }
  // Its background is to be left out (Ground: Drop).
  [[nodiscard]] bool wave_drops() const noexcept { return drop_wave_; }

  // A frame's time (microseconds): the band's share of it is what its shadows are judged against.
  void set_frame_interval(std::uint32_t micros) noexcept { share_us_ = micros / kBandShare; }
  // The card's time over the band's steps, timed one band in a few: the last since asked, if any.
  [[nodiscard]] std::optional<BandClock::Sample> take_band_sample() noexcept {
    return std::exchange(band_sample_, std::nullopt);
  }
  // How coarse the shadows are drawn now, and the last change: why, and when (none: as started).
  struct ShadowState {
    std::uint32_t scale = video::layout::ShadowScale::kFinest;
    bool fixed = false;
    std::optional<video::layout::ShadowScale::Change> change;
    Clock::time_point changed;
  };
  [[nodiscard]] const ShadowState& shadow_state() const noexcept FOC_LIFETIMEBOUND { return shadow_state_; }
  // Pictures whose band text was laid from the one kept, not drawn again (since asked).
  [[nodiscard]] std::uint32_t take_text_reused() noexcept { return std::exchange(text_reused_, 0U); }

 private:
  // The text formats: one for each element (text_look.h's TextElement, in its order).
  enum class Format : std::uint8_t { Title, Artist, Album, Track, Label, Badge, Times };
  static constexpr std::size_t kFormats = video::layout::kTextElements;
  // Where each piece of text is kept (laid out once per change).
  static constexpr std::size_t kBadgePlace = video::layout::kTextLines;
  static constexpr std::size_t kElapsedPlace = kBadgePlace + video::layout::kBadges;
  static constexpr std::size_t kTotalPlace = kElapsedPlace + 1;
  static constexpr std::size_t kNothingPlace = kTotalPlace + 1;
  static constexpr std::size_t kPlaces = kNothingPlace + 1;

  struct Label {
    std::wstring text;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    float room = 0.0F;       // the width it was laid out in
    float offset = 0.0F;     // where the text starts in it
    float width = 0.0F;      // the text's own
    float height = 0.0F;     // its lines' (a long title: smaller, or on two)
    float baseline = 0.0F;   // its first line's, from its top
    float fit = 1.0F;        // its format's size times this: shrunk to fit its column
    video::layout::Box ink;  // where its letters are, from where it is drawn
    DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_LEADING;
  };
  // A text block's one panel (Frost::Panel), its outline made once per change of its lines' boxes.
  struct Scrim {
    std::array<video::layout::Box, video::layout::kMostScrimRows> boxes{};
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> shape;
    std::size_t count = 0;
  };
  // A badge's sizes (its pill, the spaces round it), as its text's size has them.
  struct BadgeSize {
    float height = 0.0F;
    float pad = 0.0F;    // each side of its text
    float gap = 0.0F;    // between two
    float above = 0.0F;  // between the last line and the badges
  };
  // The badges a column has room for, and their row's width.
  struct Badges {
    std::array<const Label*, video::layout::kBadges> labels{};
    float width = 0.0F;
  };
  // A column's lines and badges as measured at `fit`: each line's row, and the block's height.
  struct Block {
    struct Row {
      const Label* label = nullptr;
      float height = 0.0F;
      std::size_t line = 0;
    };
    std::array<Row, video::layout::kTextLines> rows{};
    std::size_t row_count = 0;
    Badges badges;
    BadgeSize badge{};
    float height = 0.0F;
    float fit = 1.0F;
  };
  static constexpr std::size_t kColumns = 2;  // C2 centered: two

  [[nodiscard]] bool brush(ID2D1DeviceContext& canvas);
  // The label at `place` holds `text` laid out in `room` (made again only on a change).
  // `fit`: its format's size times this (a column shrunk to fit).
  [[nodiscard]] Label* laid_out(std::size_t place, Format format, const std::wstring& text, float room,
                                float height, DWRITE_TEXT_ALIGNMENT alignment,
                                float fit = 1.0F) FOC_LIFETIMEBOUND;
  // A title wider than `room` at its `size`: smaller, down to a share of it, then on two lines.
  static void fit_title(Label& label, float room, float height, float size);
  // A line's row (by Line), and a badge's sizes, at its size chosen times `fit`.
  [[nodiscard]] float row_height(std::size_t line, float fit) const noexcept;
  [[nodiscard]] BadgeSize badge_size(float fit) const noexcept;
  void fill(ID2D1DeviceContext& canvas, const D2D1_RECT_F& area, std::uint32_t colour, float alpha = 1.0F);
  // What lies under everything in `area`: the background - or, laid over the visualizer, nothing
  // (what was drawn there taken away: the visualizer shows).
  void lowest(ID2D1DeviceContext& canvas, const D2D1_RECT_F& area);
  void backdrop(ID2D1DeviceContext& canvas);
  // The backdrop stretched smoothly to a share of the band's pixels (made once per cover and
  // picture size, on a drawing context of its own); null if it cannot be made.
  [[nodiscard]] ID2D1Bitmap1* stretched(ID2D1DeviceContext& canvas);
  // The band: its backdrop, the covers, the text over them.
  // `may_relight`: only the band is drawn (paint_part) and its text is settled - its style may light
  // what it kept again, and the text is drawn again only where it did.
  void band(ID2D1DeviceContext& canvas, const NowPlaying& now, bool may_relight);
  void bar(ID2D1DeviceContext& canvas, const NowPlaying& now);
  void wave(ID2D1DeviceContext& canvas);
  void times(ID2D1DeviceContext& canvas, const NowPlaying& now);
  void times_over_cases(ID2D1DeviceContext& canvas, const NowPlaying& now);
  // The litany in a column of the middle: `first` to `last` lines (Line order), and the badges
  // (`which`: the column's panel and layer).
  void column(ID2D1DeviceContext& canvas, const video::layout::Box& area, std::size_t first, std::size_t last,
              bool badges, bool right, std::size_t which);
  // "Nothing is playing", in the middle of the text's place.
  void nothing(ID2D1DeviceContext& canvas);
  // A line laid out as `label`, drawn from (left, top): its part, its card round its letters.
  [[nodiscard]] static TextLayer::Part part_of(const Label& label, float left, float top,
                                               std::size_t line) noexcept;
  // The scrim's outline for `boxes` (made again only when they changed), filled at `alpha`.
  void fill_scrim(ID2D1DeviceContext& canvas, Scrim& scrim, std::span<const video::layout::Box> boxes,
                  float alpha);
  [[nodiscard]] static bool outline(ID2D1DeviceContext& canvas, Scrim& scrim,
                                    std::span<const video::layout::Box> boxes);
  [[nodiscard]] Badges measure_badges(float room, float fit);
  // A column's `first` to `last` lines and (`badges`) its badges, each at its size times `fit`.
  [[nodiscard]] Block measure_block(const video::layout::Box& area, std::size_t first, std::size_t last,
                                    bool badges, DWRITE_TEXT_ALIGNMENT alignment, float fit);
  // One panel behind a column's lines and badges (Frost::Panel), the block's top at `top`.
  void panel_under(ID2D1DeviceContext& canvas, const video::layout::Box& area, const Block& block, float top,
                   bool right, std::size_t which);
  // The text's finding, told as an event (the Video page; the picture test's file).
  void tell_finding(Clock::duration band);
  // A whole paint's band, by step (said when it took long: where its cost goes).
  struct BandSteps {
    Clock::duration backdrop{};
    Clock::duration covers{};
    Clock::duration text{};
  };
  void tell_band(const BandSteps& steps) const;
  // A column's text: as kept from the band before when nothing that changes reaches under it, else
  // drawn (`draw`) and kept if it can be.
  void text_column(ID2D1DeviceContext& canvas, std::size_t which, const std::function<void()>& draw);
  // The parts of `whole` the ground's opaque backdrop does not cover entirely, filled with the background.
  void fill_around_ground(ID2D1DeviceContext& canvas, const D2D1_RECT_F& whole);
  void judge_shadows(const BandClock::Sample& sample);
  // The brightest color under a box of the band (the backdrop's, and the cover's where it lies).
  [[nodiscard]] std::uint32_t ground_under(const video::layout::Box& box) const noexcept;
  // The panel's alpha that text of `colour` in `box` needs for the contrast chosen (`large`: the
  // title's).
  [[nodiscard]] float scrim_needed(std::uint32_t colour, const video::layout::Box& box,
                                   bool large) const noexcept;

  std::unique_ptr<CoverStyle> style_;
  std::wstring family_;  // the font's
  video::layout::TextSizes sizes_;
  video::layout::BandGeometry geometry_;
  video::layout::Litany litany_;
  video::layout::BrightGrid backdrop_bright_;  // where the backdrop's brightest pixels are
  video::layout::BrightGrid cover_bright_;
  video::layout::Box backdrop_crop_;
  video::layout::Box cover_crop_;
  std::array<std::uint64_t, video::layout::kMostSlots> history_{};
  std::array<std::uint64_t, video::layout::kMostSlots> next_{};
  std::array<Label, kPlaces> labels_;
  std::array<Scrim, kColumns> scrims_;
  std::array<TextLayer, kColumns> layers_;
  EdgedText times_text_;  // tight beside the band: the times over its backdrop, edged
  // Each column's text, of its sizes: under 1 where they were too tall for it (kept until its lines
  // change, so that its labels are not laid out twice each picture).
  std::array<float, kColumns> fits_{1.0F, 1.0F};
  std::array<Microsoft::WRL::ComPtr<IDWriteTextFormat>, kFormats> formats_;
  Microsoft::WRL::ComPtr<IDWriteFactory> text_factory_;
  Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap> backdrop_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> stretched_;  // the backdrop stretched (stretched())
  D2D1_SIZE_U stretched_size_{};
  D2D1_SIZE_U cover_size_{.width = 1, .height = 1};  // the current cover's (its crop, made again: retune)
  const ID2D1Bitmap* stretched_from_ = nullptr;      // (compared only: the backdrop it was made from)
  std::uint32_t history_count_ = 0;
  std::uint32_t next_count_ = 0;
  video::layout::Contrast contrast_;
  video::layout::TextEdge times_edge_;  // the text's edge and color (Black, or else white) for them
  bool times_black_ = false;
  video::layout::AccentFrom accent_from_;
  video::layout::ArtAccent art_accent_;  // the current cover's
  std::uint32_t accent_ = 0;             // this paint's
  float scale_ = 1.0F;                   // this paint's: DIPs to pixels
  float badge_caps_ = 0.0F;              // the badges' capitals' height: a badge's text is centered on them
  float times_caps_ = 0.0F;              // and the times' in their box
  bool find_ = false;                    // this paint is whole: the text's frost is found again
  bool fill_ = false;                    // the current cover fills the middle
  bool over_ = false;                    // the text may lie over the cover
  bool panel_ = false;                   // one panel behind the text (Frost::Panel)
  bool tight_bar_ = false;  // the seek bar against the picture's edge, its whole width: square ends
  bool drop_wave_ = false;  // the waveform's background left out
  // Laid over the visualizer (LayoutChoice::visual_whole): the background left out, the band's ground
  // covering it by a share.
  bool over_visual_ = false;
  float ground_share_ = 1.0F;
  BandSteps band_steps_;  // the last band's
  // The band's share of a frame's time on the card (a quarter): over it, its shadows coarser.
  static constexpr std::uint32_t kBandShare = 4;
  BandClock clock_;
  std::optional<BandClock::Sample> band_sample_;
  std::optional<CoverStyle::Relit> relit_;  // the parts of the band drawn last, if it was lit again (relight)
  video::layout::ShadowScale shadows_;
  ShadowState shadow_state_;
  std::uint32_t share_us_ = 0;
  // A column's text as last drawn (its pixels), kept while nothing it depends on changes.
  struct KeptText {
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> pixels;
    D2D1_RECT_U region{};
    std::uint32_t accent = 0;
    float scale = 0.0F;
    bool valid = false;
  };
  std::array<KeptText, kColumns> kept_text_;
  std::uint32_t text_reused_ = 0;
  ID2D1Bitmap1* wave_ = nullptr;                // the waveform's picture (the composer's), or none
  std::optional<std::uint32_t> wave_key_;       // its background's color
  Microsoft::WRL::ComPtr<ID2D1Effect> chroma_;  // leaves that out
};

}  // namespace foc::layout
