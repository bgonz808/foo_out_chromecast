// Preferences > Output > Chromecast > Render > Layout: how the cast picture is laid out - the
// classic layout, or layout C (C2: the text beside the current cover; C3: over it) with its
// band: the grids of releases before and after, the current cover's place, the litany's lines.
// The settings every style shares come first; then the 2D style's, then the 3D style's - covers
// as jewel cases: their thickness (a multi-disc release's thicker: core/video/layout/
// case_thickness.h), tilt, gloss and liveliness. Painted like the other pages
// (controls.h); edits wait for Apply, which restarts a playing cast where it is.
#include <SDK/foobar2000.h>

#include <algorithm>
#include <array>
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
using video::layout::Arrangement;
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
    flat(canvas);
    cases(canvas);
    canvas.advance(canvas.line() / 2);
    canvas.text("Apply restarts a playing cast where it is: a moment of silence.", true);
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
    // The layout is set where a picture's composer is made: a playing cast takes it from a
    // new stream, at once, where it is.
    if (changed && video_settings::send_picture()) {
      restart_stream_in_place();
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

  // What every style shares: the arrangement, the band's grids, the cover's place, the lines.
  void common(Canvas& canvas) {
    constexpr std::array<std::string_view, 3> kArrangements{"Classic", "C2", "C3"};
    constexpr std::array<std::string_view, 4> kPlaces{"Left", "Middle", "Right", "Fill"};
    constexpr std::array<std::string_view, video::layout::kLines> kLines{"Title", "Artist", "Album",
                                                                         "Track", "Label",  "Badges"};
    canvas.heading("Common");
    choice(
        canvas, "Layout", kArrangements, static_cast<std::size_t>(edited_.arrangement),
        [](LayoutContent& page, std::size_t index) {
          page.edited_.arrangement = static_cast<Arrangement>(index);
        },
        true);
    switch (edited_.arrangement) {
      case Arrangement::Classic:
        controls::note(canvas, "The cover and six lines under the visualizer");
        break;
      case Arrangement::Beside:
        controls::note(canvas, "The text beside the cover; releases before and after");
        break;
      case Arrangement::Over:
        controls::note(canvas, "The text over the cover; releases before and after");
        break;
    }
    const bool layout_c = edited_.layout_c();
    stepper(canvas, "Columns", say("{}", edited_.columns), layout_c, [](LayoutContent& page, int direction) {
      const auto moved = static_cast<std::int64_t>(page.edited_.columns) + direction;
      page.edited_.columns =
          static_cast<std::uint32_t>(std::clamp<std::int64_t>(moved, 0, video::layout::kMostColumns));
    });
    stepper(canvas, "Rows", say("{}", edited_.rows), layout_c, [](LayoutContent& page, int direction) {
      const auto moved = static_cast<std::int64_t>(page.edited_.rows) + direction;
      page.edited_.rows =
          static_cast<std::uint32_t>(std::clamp<std::int64_t>(moved, 1, video::layout::kMostRows));
    });
    if (layout_c) {
      controls::note(canvas, say("{} before, {} after; 0 columns: none", edited_.columns * edited_.rows,
                                 edited_.columns * edited_.rows));
    }
    choice(
        canvas, "Cover", kPlaces, static_cast<std::size_t>(edited_.place()),
        [](LayoutContent& page, std::size_t index) {
          const auto place = static_cast<CoverPlace>(index);
          if (page.edited_.arrangement == Arrangement::Over) {
            page.edited_.over_place = place;
          } else {
            page.edited_.beside_place = place;
          }
        },
        layout_c);
    if (layout_c && edited_.place() == CoverPlace::Middle && edited_.arrangement == Arrangement::Beside) {
      controls::note(canvas, "Centered, the text on both sides");
    } else if (layout_c && edited_.place() == CoverPlace::Fill) {
      controls::note(canvas, "Fills the middle, the text over it");
    }
    controls::switches(
        canvas, "Lines", kLines, edited_.lines, layout_c,
        [this, layout_c](std::size_t index, const RECT& place) {
          if (layout_c) {
            hits_.push_back(
                Hit{.place = place,
                    .pick = [](LayoutContent& page, std::size_t line) { page.edited_.lines ^= 1U << line; },
                    .index = index});
          }
        });
  }

  // The 2D style's own: nothing to set yet.
  static void flat(Canvas& canvas) {
    canvas.heading("2D");
    canvas.text("Flat covers with a soft shadow; those played before dimmed", true);
  }

  // A value of the cases' look stepped by `step` within its range.
  static std::uint32_t stepped(std::uint32_t value, int direction, std::uint32_t step, std::uint32_t least,
                               std::uint32_t most) {
    const std::int64_t moved =
        static_cast<std::int64_t>(value) + (static_cast<std::int64_t>(direction) * step);
    return static_cast<std::uint32_t>(std::clamp<std::int64_t>(moved, least, most));
  }

  // The 3D style: covers as CD jewel cases, drawn on the encoder's graphics card.
  void cases(Canvas& canvas) {
    constexpr std::array<std::string_view, 2> kStyles{"2D", "3D"};
    constexpr std::array<std::string_view, 3> kLiveliness{"Off", "Subtle", "Lively"};
    constexpr std::uint32_t kTenths = 10;
    canvas.heading("3D");
    const bool layout_c = edited_.layout_c();
    choice(
        canvas, "Style", kStyles, edited_.cases ? 1 : 0,
        [](LayoutContent& page, std::size_t index) { page.edited_.cases = index == 1; }, layout_c);
    if (layout_c) {
      controls::note(canvas, edited_.cases ? "Covers as CD jewel cases, a spine showing" : "Flat covers");
    }
    const bool cases = layout_c && edited_.cases;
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
        canvas, "Liveliness", kLiveliness, static_cast<std::size_t>(look.liveliness),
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
