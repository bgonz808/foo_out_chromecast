// Preferences > Output > Chromecast > Render > Layout: how the cast picture is laid out - Now
// playing, or the Timeline (layout C): the grids of releases before and after, the current cover's
// place, its text beside it or over it, the lines. Then the Timeline's covers: the side covers' size
// and spacing; Flat, or Cases - CD jewel cases: their thickness (a multi-disc release's thicker:
// core/video/layout/ case_thickness.h), tilt, gloss and motion. Painted like the other pages (controls.h);
// edits wait for Apply, which a playing cast takes in place.
#include <SDK/foobar2000.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "charts.h"
#include "component/video/layout/layout_choice.h"
#include "component/video/video_settings.h"
#include "controls.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/litany.h"
#include "live_page.h"
#include "page_ids.h"

namespace foc {
namespace {

using layout::CaseLook;
using layout::LayoutChoice;
using video::layout::CoverPlace;
using video::layout::Liveliness;

class LayoutContent final : public PageContent {
 public:
  LayoutContent() : kept_(layout::layout_choice()), edited_(kept_) {}

  int draw(HDC dc, const RECT& area) override {
    const Theme theme = current_theme();
    fill(dc, area, theme.background);
    HGDIOBJ old_font = SelectObject(dc, theme.font);
    Canvas canvas(dc, area, theme);
    hits_.clear();
    common(canvas);
    covers(canvas);
    canvas.advance(canvas.line() / 2);
    canvas.text("Apply changes a playing cast in place: no new stream.", true);
    SelectObject(dc, old_font);
    return canvas.height(area);
  }

  bool click(POINT where) override {
    for (const Hit& hit : hits_) {
      if (PtInRect(&hit.place, where) != FALSE) {
        if (hit.pick != nullptr) {
          hit.pick(*this, hit.index);
        } else if (hit.step != nullptr) {
          hit.step(*this, hit.direction);
        }
        return true;
      }
    }
    return false;
  }

  bool over_control(POINT where) override {
    return std::ranges::any_of(hits_,
                               [&where](const Hit& hit) { return PtInRect(&hit.place, where) != FALSE; });
  }

  t_uint32 state() override {
    t_uint32 flags = static_cast<t_uint32>(preferences_state::dark_mode_supported) |
                     static_cast<t_uint32>(preferences_state::resettable);
    if (!(edited_ == kept_)) {
      flags |= static_cast<t_uint32>(preferences_state::changed);
    }
    return flags;
  }

  void apply() override {
    const bool changed = !(edited_ == kept_);
    layout::save_layout_choice(edited_);
    kept_ = edited_;
    // A playing cast makes its layout again in place, the stream going on (settings_scope.h).
    if (changed && video_settings::send_picture()) {
      picture_settings_changed();
    }
  }

  void restore_defaults() override { edited_ = layout::default_layout_choice(); }

 private:
  // What a click does: picks an option of a row (or flips a switch of a row of them), or steps
  // a value. Plain functions, not std::function: the places are made at every painting.
  using Pick = void (*)(LayoutContent& page, std::size_t index);
  using Step = void (*)(LayoutContent& page, int direction);

  struct Hit {
    RECT place{};
    Pick pick = nullptr;
    std::size_t index = 0;
    Step step = nullptr;
    int direction = 0;
  };

  void choice(Canvas& canvas, std::string_view name, std::span<const std::string_view> options,
              std::size_t chosen, Pick pick, bool enabled) {
    controls::choices(canvas, name, options, chosen, enabled,
                      [this, enabled, pick](std::size_t index, const RECT& place) {
                        if (enabled) {
                          hits_.push_back(Hit{.place = place, .pick = pick, .index = index});
                        }
                      });
  }

  void stepper(Canvas& canvas, std::string_view name, std::string_view value, bool enabled, Step step) {
    const std::array<RECT, 3> places = controls::stepper(canvas, name, value, enabled);
    if (enabled) {
      hits_.push_back(Hit{.place = places[0], .step = step, .direction = -1});
      hits_.push_back(Hit{.place = places[2], .step = step, .direction = 1});
    }
  }

  // The layout, the Timeline's grids, the current cover's place, its text, the lines.
  void common(Canvas& canvas) {
    constexpr std::array<std::string_view, 2> kLayouts{"Now playing", "Timeline"};
    constexpr std::array<std::string_view, 4> kPlaces{"Left", "Middle", "Right", "Fill"};
    constexpr std::array<std::string_view, 2> kTexts{"Beside", "Over"};
    constexpr std::array<std::string_view, video::layout::kLines> kLines{"Title", "Artist", "Album",
                                                                         "Track", "Label",  "Badges"};
    canvas.heading("Common");
    choice(
        canvas, "Layout", kLayouts, edited_.timeline ? 1 : 0,
        [](LayoutContent& page, std::size_t index) { page.edited_.timeline = index == 1; }, true);
    controls::note(canvas, edited_.timeline
                               ? "Releases before and after along the bottom, the current one between"
                               : "The cover and six lines under the visualizer");
    const bool timeline = edited_.timeline;
    stepper(canvas, "Columns", say("{}", edited_.columns), timeline, [](LayoutContent& page, int direction) {
      const auto moved = static_cast<std::int64_t>(page.edited_.columns) + direction;
      page.edited_.columns =
          static_cast<std::uint32_t>(std::clamp<std::int64_t>(moved, 0, video::layout::kMostColumns));
    });
    stepper(canvas, "Rows", say("{}", edited_.rows), timeline, [](LayoutContent& page, int direction) {
      const auto moved = static_cast<std::int64_t>(page.edited_.rows) + direction;
      page.edited_.rows =
          static_cast<std::uint32_t>(std::clamp<std::int64_t>(moved, 1, video::layout::kMostRows));
    });
    if (timeline) {
      controls::note(canvas, say("{} before, {} after; 0 columns: none", edited_.columns * edited_.rows,
                                 edited_.columns * edited_.rows));
    }
    choice(
        canvas, "Cover", kPlaces, static_cast<std::size_t>(edited_.place),
        [](LayoutContent& page, std::size_t index) { page.edited_.place = static_cast<CoverPlace>(index); },
        timeline);
    const bool fill = edited_.place == CoverPlace::Fill;
    choice(
        canvas, "Text", kTexts, edited_.text_on_cover() ? 1 : 0,
        [](LayoutContent& page, std::size_t index) { page.edited_.text_over = index == 1; },
        timeline && !fill);
    if (timeline && fill) {
      controls::note(canvas, "The cover fills the middle, the text over it");
    } else if (timeline && edited_.place == CoverPlace::Middle && !edited_.text_over) {
      controls::note(canvas, "The cover centered, the text on both sides");
    }
    controls::switches(
        canvas, "Lines", kLines, edited_.lines, timeline,
        [this, timeline](std::size_t index, const RECT& place) {
          if (timeline) {
            hits_.push_back(
                Hit{.place = place,
                    .pick = [](LayoutContent& page, std::size_t line) { page.edited_.lines ^= 1U << line; },
                    .index = index});
          }
        });
  }

  // A value of the cases' look stepped by `step` within its range.
  static std::uint32_t stepped(std::uint32_t value, int direction, std::uint32_t step, std::uint32_t least,
                               std::uint32_t most) {
    const std::int64_t moved =
        static_cast<std::int64_t>(value) + (static_cast<std::int64_t>(direction) * step);
    return static_cast<std::uint32_t>(std::clamp<std::int64_t>(moved, least, most));
  }

  // The Timeline's covers: Flat, or Cases - CD jewel cases, drawn on the encoder's graphics card.
  void covers(Canvas& canvas) {
    constexpr std::array<std::string_view, 2> kStyles{"Flat", "Cases"};
    constexpr std::array<std::string_view, 3> kMotions{"Off", "Subtle", "Lively"};
    constexpr std::uint32_t kTenths = 10;
    canvas.heading("Covers");
    const bool timeline = edited_.timeline;
    choice(
        canvas, "Style", kStyles, edited_.cases ? 1 : 0,
        [](LayoutContent& page, std::size_t index) { page.edited_.cases = index == 1; }, timeline);
    if (timeline) {
      controls::note(canvas, edited_.cases ? "CD jewel cases, a spine showing"
                                           : "Flat covers with a soft shadow; those played before dimmed");
    }
    spacing(canvas, timeline && edited_.columns != 0);
    const bool cases = timeline && edited_.cases;
    const CaseLook& look = edited_.cases_look;
    stepper(canvas, "Thickness", say("{}.{} mm", look.thickness / kTenths, look.thickness % kTenths), cases,
            [](LayoutContent& page, int direction) {
              CaseLook& edited = page.edited_.cases_look;
              edited.thickness = stepped(edited.thickness, direction, CaseLook::kThicknessStep,
                                         CaseLook::kLeastThickness, CaseLook::kMostThickness);
            });
    if (cases) {
      controls::note(canvas, "Multi-disc: 3-4 discs +8 mm, 5-6 +16, 7 or more +24");
    }
    stepper(canvas, "Tilt", say("{}°", look.tilt), cases, [](LayoutContent& page, int direction) {
      CaseLook& edited = page.edited_.cases_look;
      edited.tilt = stepped(edited.tilt, direction, CaseLook::kTiltStep, 0, CaseLook::kMostTilt);
    });
    stepper(canvas, "Gloss", say("{}%", look.gloss), cases, [](LayoutContent& page, int direction) {
      CaseLook& edited = page.edited_.cases_look;
      edited.gloss = stepped(edited.gloss, direction, CaseLook::kGlossStep, 0, 100);
    });
    choice(
        canvas, "Motion", kMotions, static_cast<std::size_t>(look.liveliness),
        [](LayoutContent& page, std::size_t index) {
          page.edited_.cases_look.liveliness = static_cast<Liveliness>(index);
        },
        cases);
    if (cases) {
      controls::note(canvas, look.liveliness == Liveliness::Off
                                 ? "Still; turned by the tilt"
                                 : "The cases turn gently: the band is new in every picture");
    }
  }

  // The side covers' size, and the spaces between them: shares of a cover.
  void spacing(Canvas& canvas, bool sides) {
    constexpr std::uint32_t kSizeStep = 5;
    constexpr std::uint32_t kSpacingStep = 2;
    stepper(canvas, "Size", say("{}%", edited_.size), sides, [](LayoutContent& page, int direction) {
      page.edited_.size = static_cast<std::uint16_t>(stepped(
          page.edited_.size, direction, kSizeStep, video::layout::kLeastSize, video::layout::kMostSize));
    });
    if (sides) {
      const video::layout::BandGeometry band = video::layout::band_geometry(edited_.shape());
      controls::note(canvas, say("{} px at 1080p; 100%: as large as the {} allow", std::lround(band.cell),
                                 band.narrowed ? "columns" : "rows"));
    }
    stepper(canvas, "Spacing across", say("{}%", edited_.across), sides,
            [](LayoutContent& page, int direction) {
              page.edited_.across = static_cast<std::uint16_t>(
                  stepped(page.edited_.across, direction, kSpacingStep, 0, video::layout::kMostSpacing));
            });
    stepper(canvas, "Spacing down", say("{}%", edited_.down), sides && edited_.rows > 1,
            [](LayoutContent& page, int direction) {
              page.edited_.down = static_cast<std::uint16_t>(
                  stepped(page.edited_.down, direction, kSpacingStep, 0, video::layout::kMostSpacing));
            });
    if (sides) {
      controls::note(canvas, "Of a cover's width");
    }
  }

  std::vector<Hit> hits_;  // (its room kept from one painting to the next)
  LayoutChoice kept_;
  LayoutChoice edited_;
};

class LayoutPage : public preferences_page_v3 {
 public:
  const char* get_name() override { return "Layout"; }
  GUID get_guid() override { return pages::kLayoutPage; }
  GUID get_parent_guid() override { return pages::kRenderPage; }
  preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent,
                                             preferences_page_callback::ptr callback) override {
    return fb2k::service_new<LivePageInstance>(parent, std::make_shared<LayoutContent>(), std::move(callback),
                                               get_name());
  }
};

preferences_page_factory_t<LayoutPage> g_layout_page;

}  // namespace
}  // namespace foc
