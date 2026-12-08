// Layout C (the user, 2026-12-07): the visualizer the picture's width, a seek bar its width and
// the times under it; along the bottom the band - the current cover blurred and darkened behind
// it all, the releases played before (left) and to come (right), the current cover, and the
// litany beside it (C2) or over it (C3) on one scrim shaped to its lines (scrim_shape.h), strong
// enough for 4.5:1 against the brightest of what is under each, with a shadow. Drawn whole when the
// track, a cover, the band or the accent changes; the visualizer, the bar and the times alone as
// they change, as the classic layout's are; the band alone for every picture while its covers
// move (the 3D style's Liveliness). Where everything goes: core/video/layout/band_grid.h. The
// covers themselves are the style's (cover_style.h); the rest is drawn here, for every style.
#pragma once

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

#include "component/video/compose/layout_painter.h"
#include "component/video/layout/band_worker.h"
#include "component/video/layout/cover_style.h"
#include "component/video/layout/layout_choice.h"
#include "core/attributes.h"
#include "core/video/layout/backdrop.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/contrast.h"
#include "core/video/layout/litany.h"
#include "core/video/layout/scrim_shape.h"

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

  // The current cover (and the band's backdrop made from it); empty pixels: none.
  void set_cover(ID2D1DeviceContext& target, const CoverPixels& cover);
  // The track's text.
  void set_litany(const video::layout::Litany& litany);
  // The releases around the track; their covers go to the card (the plan's pixels may go after).
  void set_band(ID2D1DeviceContext& target, const BandPlan& plan);
  // Covers out of the band for a while are let go.
  void let_go_unused(Clock::time_point now) noexcept;
  // The band is drawn again for every picture (its covers move).
  [[nodiscard]] bool moving() const noexcept { return style_->moving(); }

  // As Painter's (layout_painter.h): the whole picture, or one part of one painted whole before.
  void paint(ID2D1DeviceContext& canvas, const NowPlaying& now,
             const std::function<void(D2D1_RECT_F)>& visualiser);
  void paint_part(ID2D1DeviceContext& canvas, float scale, Painter::Part part, const NowPlaying& now,
                  const std::function<void(D2D1_RECT_F)>& visualiser);
  [[nodiscard]] int bar_pixels(const NowPlaying& now, float scale) const noexcept;

 private:
  // The text formats.
  enum class Format : std::uint8_t { Title, Artist, Album, Small, Badge };
  static constexpr std::size_t kFormats = 5;
  // Where each piece of text is kept (laid out once per change).
  static constexpr std::size_t kBadgePlace = video::layout::kTextLines;
  static constexpr std::size_t kElapsedPlace = kBadgePlace + video::layout::kBadges;
  static constexpr std::size_t kTotalPlace = kElapsedPlace + 1;
  static constexpr std::size_t kNothingPlace = kTotalPlace + 1;
  static constexpr std::size_t kPlaces = kNothingPlace + 1;

  struct Label {
    std::wstring text;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    float room = 0.0F;    // the width it was laid out in
    float offset = 0.0F;  // where the text starts in it
    float width = 0.0F;   // the text's own
    float height = 0.0F;  // its lines' (a long title: smaller, or on two)
    DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_LEADING;
  };
  // A text block's one scrim, its outline made once per change of its lines' boxes.
  struct Scrim {
    std::array<video::layout::Box, video::layout::kMostScrimRows> boxes{};
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> shape;
    std::size_t count = 0;
  };
  // The badges a column has room for, and their row's width.
  struct Badges {
    std::array<const Label*, video::layout::kBadges> labels{};
    float width = 0.0F;
  };
  static constexpr std::size_t kScrims = 2;  // a column each (C2 centered: two)

  [[nodiscard]] bool brush(ID2D1DeviceContext& canvas);
  // The label at `place` holds `text` laid out in `room` (made again only on a change).
  [[nodiscard]] Label* laid_out(std::size_t place, Format format, const std::wstring& text, float room,
                                float height, DWRITE_TEXT_ALIGNMENT alignment) FOC_LIFETIMEBOUND;
  // A title wider than `room`: smaller, down to a least size, then on two lines.
  static void fit_title(Label& label, float room, float height);
  void fill(ID2D1DeviceContext& canvas, const D2D1_RECT_F& area, std::uint32_t colour, float alpha = 1.0F);
  void backdrop(ID2D1DeviceContext& canvas);
  // The band: its backdrop, the covers, the text over them.
  void band(ID2D1DeviceContext& canvas, const NowPlaying& now);
  void bar(ID2D1DeviceContext& canvas, const NowPlaying& now);
  void times(ID2D1DeviceContext& canvas, const NowPlaying& now);
  // The litany in a column of the middle: `first` to `last` lines (Line order), and the badges,
  // on one scrim (`scrim`: the column's).
  void column(ID2D1DeviceContext& canvas, const video::layout::Box& area, std::size_t first, std::size_t last,
              bool badges, bool right, Scrim& scrim);
  // The scrim's outline for `boxes` (made again only when they changed), filled at `alpha`.
  void fill_scrim(ID2D1DeviceContext& canvas, Scrim& scrim, std::span<const video::layout::Box> boxes,
                  float alpha);
  [[nodiscard]] static bool outline(ID2D1DeviceContext& canvas, Scrim& scrim,
                                    std::span<const video::layout::Box> boxes);
  // A line of text on its own scrim, with its shadow ("Nothing is playing").
  void line(ID2D1DeviceContext& canvas, const Label& label, float left, float top, float height,
            std::uint32_t colour);
  // Text with its shadow.
  void text(ID2D1DeviceContext& canvas, const Label& label, float left, float top, std::uint32_t colour);
  [[nodiscard]] Badges measure_badges(float room);
  void badge_row(ID2D1DeviceContext& canvas, const Badges& badges, float left, float top);
  // The brightest color under a box of the band (the backdrop's, and the cover's where it lies).
  [[nodiscard]] std::uint32_t ground_under(const video::layout::Box& box) const noexcept;

  std::unique_ptr<CoverStyle> style_;
  video::layout::BandGeometry geometry_;
  video::layout::Litany litany_;
  video::layout::BrightGrid backdrop_bright_;  // where the backdrop's brightest pixels are
  video::layout::BrightGrid cover_bright_;
  video::layout::Box backdrop_crop_;
  video::layout::Box cover_crop_;
  std::array<std::uint64_t, video::layout::kMostSlots> history_{};
  std::array<std::uint64_t, video::layout::kMostSlots> next_{};
  std::array<Label, kPlaces> labels_;
  std::array<Scrim, kScrims> scrims_;
  std::array<Microsoft::WRL::ComPtr<IDWriteTextFormat>, kFormats> formats_;
  Microsoft::WRL::ComPtr<IDWriteFactory> text_factory_;
  Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap> backdrop_;
  std::uint32_t history_count_ = 0;
  std::uint32_t next_count_ = 0;
  std::uint32_t accent_ = 0;  // this paint's
  bool fill_ = false;         // the current cover fills the middle
  bool over_ = false;         // the text may lie over the cover
};

}  // namespace foc::layout
