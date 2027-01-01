// Preferences > Output > Chromecast > Render > Layout: how the cast picture is laid out - Now
// playing, or the Timeline (layout C): the grids of releases before and after, the current cover's
// place, its text beside it or over it, the lines. The text's style: its color, edge, frost and
// contrast (core/video/layout/text_look.h). Then the Timeline's covers: the side covers' size and
// spacing; Flat, or Cases - CD jewel cases: their thickness (a multi-disc release's thicker:
// core/video/layout/case_thickness.h), tilt, gloss and motion. Painted like the other pages
// (controls.h); edits wait for Apply, which a playing cast takes in place.
#include <SDK/foobar2000.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "charts.h"
#include "component/video/layout/layout_choice.h"
#include "component/video/layout/layout_font.h"
#include "component/video/video_settings.h"
#include "controls.h"
#include "core/attributes.h"
#include "core/net.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/litany.h"
#include "core/video/layout/text_look.h"
#include "live_page.h"
#include "page_ids.h"
#include "script_dialog.h"

namespace foc {
namespace {

using layout::CaseLook;
using layout::LayoutChoice;
using video::layout::AccentFrom;
using video::layout::BarFit;
using video::layout::BarGround;
using video::layout::BarLook;
using video::layout::BarPlace;
using video::layout::CaseTray;
using video::layout::Contrast;
using video::layout::CoverPlace;
using video::layout::FontSource;
using video::layout::Frost;
using video::layout::Liveliness;
using video::layout::SpineGround;
using video::layout::SpineReads;
using video::layout::TextColour;
using video::layout::TextEdge;
using video::layout::TextElement;
using video::layout::UiFont;
using video::layout::VisualLight;

// What a row is about. Its note is shown on its section's help line while the pointer is over it -
// else the note of the one last changed there, else of the section's first row: one line a section,
// always there (the page as tall whatever is chosen).
enum class Topic : std::uint8_t {
  None,
  // Common
  Layout,
  Grid,
  Cover,
  Text,
  Lines,
  BarPlace,
  BarFit,
  BarLook,
  BarGround,
  WaveHeight,
  Accent,
  VisualPlace,
  Backdrop,
  BandHeight,
  // Text style
  Colour,
  Edge,
  Frost,
  Contrast,
  // Font
  Font,
  UiFont,
  TextSize,
  ElementSize,
  // Covers
  Style,
  FillEdge,
  CoverSize,
  Overlap,
  Spacing,
  Scatter,
  Askew,
  Perspective,
  Tilt,
  Thickness,
  Gloss,
  Motion,
  VisualLight,
  Tray,
  SpineGround,
  SpineReads,
  SpineText,
  FaceOut,
  FaceIf,
};
constexpr std::size_t kSections = 4;  // Common, Text style, Font, Covers
constexpr std::array<Topic, kSections> kFirsts{Topic::Layout, Topic::Colour, Topic::Font, Topic::Style};
constexpr std::size_t section_of(Topic topic) noexcept {
  if (topic < Topic::Colour) {
    return 0;
  }
  if (topic < Topic::Font) {
    return 1;
  }
  return topic < Topic::Style ? 2 : 3;
}

constexpr std::array<std::string_view, 3> kColourNotes{"White or black, whichever needs less frost",
                                                       "White, with dark edges and frost",
                                                       "Black, with light edges and frost"};
constexpr std::array<std::string_view, 6> kEdgeNotes{"A soft rim close around the letters",
                                                     "A drop shadow",
                                                     "A wider, softer drop shadow",
                                                     "A wide, soft glow",
                                                     "A thin outline",
                                                     "The letters alone"};
constexpr std::array<std::string_view, 5> kFrostNotes{
    "Follows the words, only where a line needs it", "A card per line and badge, only where needed",
    "A soft-edged card per line, only where needed", "The text straight on the picture",
    "One panel behind all of the text"};
constexpr std::array<std::string_view, 2> kContrastNotes{
    "The frost's aim: 4.5:1, the title 3:1 - readable across a room",
    "The frost's aim: 3:1 throughout - more of the cover shows"};
constexpr std::array<std::string_view, 2> kBarLookNotes{
    "A thin bar, the played part in the accent color",
    "The Waveform Minibar's picture of the track; the bar where it isn't installed"};
constexpr std::array<std::string_view, 2> kBarGroundNotes{
    "The waveform on its own background", "The waveform alone: its background color left out"};
constexpr std::array<std::string_view, 2> kVisualPlaceNotes{
    "The visualizer in its own area of the picture", "The visualizer fills the picture, the layout over it"};
constexpr std::array<std::string_view, 3> kBarPlaceNotes{"Under the band, at the screen's bottom",
                                                         "Between the visualizer and the band",
                                                         "Over the visualizer, at the screen's top"};

class LayoutContent final : public PageContent {
 public:
  LayoutContent() : kept_(layout::layout_choice()), edited_(kept_) {}

  int draw(HDC dc, const RECT& area) override {
    const Theme theme = current_theme();
    fill(dc, area, theme.background);
    HGDIOBJ old_font = SelectObject(dc, theme.font);
    Canvas canvas(dc, area, theme);
    canvas.set_labels(canvas.line() * kLabelLines);
    hits_.clear();
    areas_.clear();
    wheels_.clear();
    common(canvas);
    text_style(canvas);
    font(canvas);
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
        changed_ = hit.topic;
        return true;
      }
    }
    return false;
  }

  bool wheel(POINT where, int steps) override {
    const Wheel* found = wheel_at(where);
    if (found == nullptr || steps == 0) {
      return false;
    }
    for (int step = 0; step < std::abs(steps); ++step) {
      found->step(*this, steps > 0 ? 1 : -1);
    }
    changed_ = found->topic;
    return true;
  }

  std::optional<RECT> wheel_place(POINT where) override {
    const Wheel* found = wheel_at(where);
    return found != nullptr ? std::optional<RECT>(found->place) : std::nullopt;
  }

  std::span<const RECT> wheel_ready(std::optional<POINT> where) FOC_LIFETIMEBOUND override {
    const Wheel* found = where.has_value() ? wheel_at(*where) : nullptr;
    const std::optional<RECT> now = found != nullptr ? std::optional<RECT>(found->place) : std::nullopt;
    if (now.has_value() == ready_.has_value() && (!now.has_value() || EqualRect(&*now, &*ready_) != FALSE)) {
      return {};
    }
    ready_places_ = {ready_.value_or(RECT{}), now.value_or(RECT{})};  // (an empty one paints nothing)
    ready_ = now;
    return ready_places_;
  }

  std::optional<RECT> repeats(POINT where) override {
    const auto found = std::ranges::find_if(hits_, [&where](const Hit& hit) {
      return hit.step != nullptr && PtInRect(&hit.place, where) != FALSE;
    });
    return found != hits_.end() ? std::optional<RECT>(found->place) : std::nullopt;
  }

  bool over_control(POINT where) override {
    return std::ranges::any_of(hits_,
                               [&where](const Hit& hit) { return PtInRect(&hit.place, where) != FALSE; });
  }

  std::span<const RECT> hover(std::optional<POINT> where) FOC_LIFETIMEBOUND override {
    Topic over = Topic::None;
    if (where.has_value()) {
      const auto found = std::ranges::find_if(
          areas_, [&where](const Area& area) { return PtInRect(&area.place, *where) != FALSE; });
      over = found != areas_.end() ? found->topic : Topic::None;
    }
    if (over == hovered_) {
      return {};
    }
    hovered_ = over;
    return help_places_;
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
      cast_settings_changed();
    }
  }

  void restore_defaults() override { edited_ = layout::default_layout_choice(); }

 private:
  static constexpr int kLabelLines = 6;        // the labels' column, in line heights
  static constexpr int kSecondLabelLines = 5;  // a pair's second's
  static constexpr int kValueTenths = 35;      // a stepper's value: three and a half lines wide
  static constexpr int kTenth = 10;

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
    Topic topic = Topic::None;
  };
  // A stepper, for the mouse wheel: its buttons and value, what a step does.
  struct Wheel {
    RECT place{};
    Step step = nullptr;
    Topic topic = Topic::None;
  };
  // A row (or a pair's half, or a group of a row): where the pointer shows its note.
  struct Area {
    RECT place{};
    Topic topic = Topic::None;
  };
  // A group of pills: one choice of `options`, or with `switches`, a switch each (bits of `chosen`).
  struct Group {
    Topic topic = Topic::None;
    std::span<const std::string_view> options;
    std::uint32_t chosen = 0;
    Pick pick = nullptr;
    bool enabled = false;
    bool switches = false;
  };

  // A row of pills: its label, the group.
  void choice(Canvas& canvas, std::string_view name, const Group& group) {
    const int top = canvas.top();
    controls::label(canvas, name, group.enabled);
    (void)pills(canvas, canvas.left() + canvas.labels(), group);
    controls::end_row(canvas);
    areas_.push_back(
        Area{.place = RECT{canvas.left(), top, canvas.right(), canvas.top()}, .topic = group.topic});
  }

  // A row of two groups of pills: `first` after the row's label, then `second` after its own.
  void choices(Canvas& canvas, std::string_view name, const Group& first, std::string_view second_name,
               const Group& second) {
    const int top = canvas.top();
    controls::label(canvas, name, first.enabled);
    const int space = canvas.line();
    const int middle = pills(canvas, canvas.left() + canvas.labels(), first) + (space / 2);
    const int end = pills(
        canvas, controls::inline_label(canvas, middle + (space / 2), second_name, second.enabled), second);
    controls::end_row(canvas);
    areas_.push_back(Area{.place = RECT{canvas.left(), top, middle, canvas.top()}, .topic = first.topic});
    areas_.push_back(Area{.place = RECT{middle, top, end, canvas.top()}, .topic = second.topic});
  }

  int pills(Canvas& canvas, int left, const Group& group) {
    return controls::pills(
        canvas, left, group.options, group.chosen, group.switches, group.enabled,
        [this, &group](std::size_t index, const RECT& place) {
          if (group.enabled) {
            hits_.push_back(Hit{.place = place, .pick = group.pick, .index = index, .topic = group.topic});
          }
        });
  }

  void stepper(Canvas& canvas, Topic topic, std::string_view name, std::string_view value, bool enabled,
               Step step) {
    const int top = canvas.top();
    const std::array<RECT, 3> places =
        controls::stepper(canvas, name, value, enabled, canvas.line() * kValueTenths / kTenth);
    if (enabled) {
      hits_.push_back(Hit{.place = places[0], .step = step, .direction = -1, .topic = topic});
      hits_.push_back(Hit{.place = places[2], .step = step, .direction = 1, .topic = topic});
      const RECT whole{places[0].left, places[0].top, places[2].right, places[2].bottom};
      wheels_.push_back(Wheel{.place = whole, .step = step, .topic = topic});
      if (ready_.has_value() && EqualRect(&*ready_, &whole) != FALSE) {
        controls::ring(canvas.dc(), places[1], canvas.theme().accent);  // (the wheel steps it)
      }
    }
    areas_.push_back(Area{.place = RECT{canvas.left(), top, canvas.right(), canvas.top()}, .topic = topic});
  }

  // The section's help line: the note of the row the pointer is over, else of the one last changed
  // there, else of its first.
  void help(Canvas& canvas, std::size_t section) {
    Topic shown = kFirsts.at(section);
    if (hovered_ != Topic::None && section_of(hovered_) == section) {
      shown = hovered_;
    } else if (changed_ != Topic::None && section_of(changed_) == section) {
      shown = changed_;
    }
    const int top = canvas.top();
    canvas.text(note(shown), true);
    help_places_.at(section) = RECT{canvas.left(), top, canvas.right(), canvas.top()};
  }

  // A row's note.
  [[nodiscard]] Line note(Topic topic) {
    using namespace std::string_view_literals;
    const bool timeline = edited_.timeline;
    if (!timeline && topic != Topic::Layout) {
      return "With the Timeline layout"sv;
    }
    switch (topic) {
      case Topic::None:
      case Topic::Layout:
        break;
      case Topic::Grid: {
        const std::uint32_t slots = edited_.columns * edited_.rows;
        return say("{} before, {} after; 0 columns: none", slots, slots);
      }
      case Topic::Cover:
      case Topic::Text:
        return place_note(topic == Topic::Text);
      case Topic::Lines:
        return "The lines of text; Badges: the format and its rates"sv;
      case Topic::BarPlace:
        return kBarPlaceNotes.at(static_cast<std::size_t>(edited_.bar_place));
      case Topic::BarFit:
        return bar_fit_note();
      case Topic::BarLook:
        return kBarLookNotes.at(static_cast<std::size_t>(edited_.bar_look));
      case Topic::BarGround:
        return edited_.bar_look == BarLook::Waveform
                   ? kBarGroundNotes.at(static_cast<std::size_t>(edited_.bar_ground))
                   : "With the waveform: its background kept or left out"sv;
      case Topic::WaveHeight:
        return "The waveform's strip; the visualizer gives way"sv;
      case Topic::Accent:
        return edited_.accent == AccentFrom::Art
                   ? "The seek bar and badges: the cover's main color, else foobar2000's"sv
                   : "The seek bar and badges: foobar2000's highlight color"sv;
      case Topic::VisualPlace:
        return kVisualPlaceNotes.at(static_cast<std::size_t>(edited_.visual_place));
      case Topic::Backdrop:
        return "With Whole picture: how much the backdrop covers the visualizer"sv;
      case Topic::BandHeight:
        return "Height of the band, percent of the picture"sv;
      case Topic::Colour:
        return kColourNotes.at(static_cast<std::size_t>(edited_.colour));
      case Topic::Edge:
        return kEdgeNotes.at(static_cast<std::size_t>(edited_.edge));
      case Topic::Frost:
        return kFrostNotes.at(static_cast<std::size_t>(edited_.frost));
      case Topic::Contrast:
        return edited_.frost == Frost::Off ? "With frost: how much of it the text asks for"sv
                                           : kContrastNotes.at(static_cast<std::size_t>(edited_.contrast));
      case Topic::Font:
        if (edited_.font == FontSource::Custom) {
          return "Custom again to choose another"sv;
        }
        return edited_.font == FontSource::Foobar ? "One of foobar2000's Default UI fonts"sv
                                                  : "The component's own"sv;
      case Topic::UiFont:
        return edited_.font == FontSource::Foobar ? "Which of foobar2000's fonts"sv
                                                  : "With Font: foobar2000"sv;
      case Topic::TextSize:
        return "All of the text; each element after it, in pixels at 1080p"sv;
      case Topic::ElementSize:
        return "In pixels at 1080p, then scaled by Size"sv;
      case Topic::Style:
      case Topic::FillEdge:
      case Topic::CoverSize:
      case Topic::Overlap:
      case Topic::Spacing:
      case Topic::Scatter:
      case Topic::Askew:
      case Topic::Perspective:
      case Topic::Tilt:
      case Topic::Thickness:
      case Topic::Gloss:
      case Topic::Motion:
      case Topic::VisualLight:
      case Topic::Tray:
      case Topic::SpineGround:
      case Topic::SpineReads:
      case Topic::SpineText:
      case Topic::FaceOut:
      case Topic::FaceIf:
        return covers_note(topic);
    }
    return timeline ? "Releases before and after along the bottom, the current one between"sv
                    : "The cover and six lines under the visualizer"sv;
  }

  // The current cover's place's note, or (`text`) its text's.
  [[nodiscard]] std::string_view place_note(bool text) const noexcept {
    if (edited_.place == CoverPlace::Fill) {
      return text ? "Over the cover: it fills the middle" : "The cover fills the middle, the text over it";
    }
    if (text) {
      return edited_.text_over ? "The text over the cover" : "The text beside the cover";
    }
    return edited_.place == CoverPlace::Middle && !edited_.text_over
               ? "The cover centered, the text on both sides"
               : "The current cover's place between the grids";
  }

  // The visualizer's light's note: what it lights and when - and, lit while still, what that costs.
  [[nodiscard]] static std::string_view visual_light_note(const CaseLook& look) noexcept {
    const bool still = look.liveliness == Liveliness::Off;
    switch (look.visual_light) {
      case VisualLight::Off:
        return "The cases lit by the room and the backdrop only";
      case VisualLight::WithMotion:
        return still ? "Only while the cases move: none now, with Motion off"
                     : "The visualizer's colors on the cases as they move";
      case VisualLight::Always:
        return still ? "Also still: the band is new in every picture, as with Motion"
                     : "The visualizer's colors on the cases, moving or still";
    }
    return "";
  }

  [[nodiscard]] std::string_view bar_fit_note() const noexcept {
    if (edited_.bar_fit != BarFit::Tight) {
      return "Inset from the screen's edges, the times on a strip";
    }
    return edited_.bar_place != BarPlace::Top ? "The screen's whole width; the times on the band"
                                              : "The screen's whole width, against its top";
  }

  // The cases' own rows' notes: their motion, light, tray and spines.
  [[nodiscard]] std::string_view case_look_note(Topic topic) const noexcept {
    const CaseLook& look = edited_.cases_look;
    if (topic == Topic::Motion) {
      return look.liveliness == Liveliness::Off ? "Still; turned by the tilt"
                                                : "The cases turn gently: the band is new in every picture";
    }
    if (topic == Topic::VisualLight) {
      return visual_light_note(look);
    }
    if (topic == Topic::Tray) {
      return look.tray == CaseTray::Black ? "Black, as most CD trays are"
                                          : "Clear, like the rest of the case";
    }
    if (topic == Topic::SpineGround) {
      return look.spine_ground == SpineGround::Art ? "The cover's edges wrapped round onto the spines"
                                                   : "Dark spines";
    }
    if (topic == Topic::SpineReads) {
      return look.spine_reads == SpineReads::Down ? "Top to bottom, as printed in the US, the UK and Japan"
                                                  : "Bottom to top, as printed in much of Europe";
    }
    return "Title formatting at the spines' start, middle and end";
  }

  // Overlap's note: side by side, overlapped (cases: on to Shelf), Shelf.
  [[nodiscard]] std::string_view overlap_note() const noexcept {
    const bool cases = edited_.cases;
    if (cases && edited_.overlap >= video::layout::kShelfOverlap) {
      return "Spines side by side, touching; thicker cases make room";
    }
    if (edited_.overlap == 0) {
      return "Covers side by side; overlapped, a stack toward the current";
    }
    return cases ? "Each cover hides part of the next; past 90%, a shelf"
                 : "Each cover hides part of the next";
  }

  // Face out's notes: Shelf only; how often; the condition.
  [[nodiscard]] std::string_view face_out_note(Topic topic) const noexcept {
    if (edited_.overlap < video::layout::kShelfOverlap) {
      return "With Overlap at Shelf";
    }
    if (topic == Topic::FaceIf) {
      return edited_.cases_look.face_out == video::layout::FaceOut::Never
                 ? "With Face out"
                 : "Only releases it gives anything but 0 for; e.g. $ifgreater(%rating%,3,1,)";
    }
    switch (edited_.cases_look.face_out) {
      case video::layout::FaceOut::Never:
        return "Every case spine out";
      case video::layout::FaceOut::NowAndThen:
        return "About one release in 8 shows its cover; its neighbors make room";
      case video::layout::FaceOut::Often:
        return "About one release in 3 shows its cover; its neighbors make room";
      case video::layout::FaceOut::Always:
        return "Every release shows its cover (those the condition picks, if set)";
    }
    return {};
  }

  // A Covers row's note.
  [[nodiscard]] Line covers_note(Topic topic) {
    using namespace std::string_view_literals;
    const bool cases = edited_.cases;
    if (!cases && (topic == Topic::Tilt || topic == Topic::Thickness || topic == Topic::Gloss ||
                   topic >= Topic::Motion)) {
      return topic == Topic::Tilt ? "Cases only; flat covers turn by Perspective"sv : "Cases only"sv;
    }
    if (edited_.columns == 0 && topic != Topic::Style && topic != Topic::FillEdge) {
      return "With columns: the covers before and after"sv;
    }
    switch (topic) {
      case Topic::FillEdge:
        return edited_.place == CoverPlace::Fill ? "The filling cover's edges: any mix of these"sv
                                                 : "For a cover set to Fill"sv;
      case Topic::CoverSize: {
        const video::layout::BandGeometry band = video::layout::band_geometry(edited_.shape());
        const bool seen = edited_.cases && band.slots > 0;  // (a case: as tall as it is seen)
        return say("{} px{} at 1080p; 100%: as large as the rows allow{}",
                   std::lround(seen ? band.history.at(0).height() : band.cell), seen ? " tall" : "",
                   band.clipped ? "; outer columns cut at the edge" : "");
      }
      case Topic::Overlap:
        return overlap_note();
      case Topic::Spacing:
        return edited_.rows > 1 ? "Between the covers, of a cover's width"sv
                                : "Between the covers, of a cover's width; down: with 2 rows or more"sv;
      case Topic::Scatter:
        return "A loose pile: each release lies a little moved and turned"sv;
      case Topic::Askew:
        return "Neighbors turned one way, then the other"sv;
      case Topic::Perspective:
        return cases ? "Flat covers only; cases turn by Tilt"sv
                     : "Flat covers turned to face the middle, as the cases do"sv;
      case Topic::Tilt:
        return "How far the cases turn to face the middle"sv;
      case Topic::Thickness:
        return "Multi-disc: 3-4 discs +8 mm, 5-6 +16, 7 or more +24"sv;
      case Topic::Gloss:
        return "The shine on the cases"sv;
      case Topic::Motion:
      case Topic::VisualLight:
      case Topic::Tray:
      case Topic::SpineGround:
      case Topic::SpineReads:
      case Topic::SpineText:
        return case_look_note(topic);
      case Topic::FaceOut:
      case Topic::FaceIf:
        return face_out_note(topic);
      case Topic::None:
      case Topic::Layout:
      case Topic::Grid:
      case Topic::Cover:
      case Topic::Text:
      case Topic::Lines:
      case Topic::BarPlace:
      case Topic::BarFit:
      case Topic::BarLook:
      case Topic::BarGround:
      case Topic::WaveHeight:
      case Topic::Accent:
      case Topic::VisualPlace:
      case Topic::Backdrop:
      case Topic::BandHeight:
      case Topic::Colour:
      case Topic::Edge:
      case Topic::Frost:
      case Topic::Contrast:
      case Topic::Font:
      case Topic::UiFont:
      case Topic::TextSize:
      case Topic::ElementSize:
      case Topic::Style:
        break;
    }
    return cases ? "CD jewel cases, a spine showing"sv
                 : "Flat covers with a soft shadow; those played before dimmed"sv;
  }

  // The layout, the Timeline's grids, the current cover's place, its text, the lines, the seek bar.
  void common(Canvas& canvas) {
    constexpr std::array<std::string_view, 2> kLayouts{"Now playing", "Timeline"};
    constexpr std::array<std::string_view, 3> kBarPlaces{"Bottom", "Middle", "Top"};
    constexpr std::array<std::string_view, 2> kBarFits{"Tight", "Padded"};
    constexpr std::array<std::string_view, 2> kBarLooks{"Bar", "Waveform"};
    constexpr std::array<std::string_view, 2> kBarGrounds{"Keep", "Drop"};
    constexpr std::array<std::string_view, 2> kAccents{"Album art", "foobar2000"};
    constexpr std::array<std::string_view, 2> kVisualPlaces{"Own area", "Whole picture"};
    constexpr std::array<std::string_view, 4> kPlaces{"Left", "Middle", "Right", "Fill"};
    constexpr std::array<std::string_view, 2> kTexts{"Beside", "Over"};
    constexpr std::array<std::string_view, video::layout::kLines> kLines{"Title", "Artist", "Album",
                                                                         "Track", "Label",  "Badges"};
    canvas.heading("Common");
    choice(canvas, "Layout",
           Group{.topic = Topic::Layout,
                 .options = kLayouts,
                 .chosen = edited_.timeline ? 1U : 0U,
                 .pick = [](LayoutContent& page, std::size_t index) { page.edited_.timeline = index == 1; },
                 .enabled = true});
    const bool timeline = edited_.timeline;
    {
      controls::Pair pair(canvas, canvas.line() * kSecondLabelLines);
      stepper(canvas, Topic::Grid, "Columns", say("{}", edited_.columns), timeline,
              [](LayoutContent& page, int direction) {
                page.edited_.columns =
                    stepped(page.edited_.columns, direction, 1, 0, video::layout::kMostColumns);
              });
      pair.second();
      stepper(canvas, Topic::Grid, "Rows", say("{}", edited_.rows), timeline,
              [](LayoutContent& page, int direction) {
                page.edited_.rows = stepped(page.edited_.rows, direction, 1, 1, video::layout::kMostRows);
              });
    }
    const bool fill = edited_.place == CoverPlace::Fill;
    choices(canvas, "Cover",
            Group{.topic = Topic::Cover,
                  .options = kPlaces,
                  .chosen = static_cast<std::uint32_t>(edited_.place),
                  .pick = [](LayoutContent& page,
                             std::size_t index) { page.edited_.place = static_cast<CoverPlace>(index); },
                  .enabled = timeline},
            "Text",
            Group{.topic = Topic::Text,
                  .options = kTexts,
                  .chosen = edited_.text_on_cover() ? 1U : 0U,
                  .pick = [](LayoutContent& page, std::size_t index) { page.edited_.text_over = index == 1; },
                  .enabled = timeline && !fill});
    choice(canvas, "Lines",
           Group{.topic = Topic::Lines,
                 .options = kLines,
                 .chosen = edited_.lines,
                 .pick =
                     [](LayoutContent& page, std::size_t line) {
                       page.edited_.lines = static_cast<std::uint16_t>(page.edited_.lines ^ (1U << line));
                     },
                 .enabled = timeline,
                 .switches = true});
    choices(canvas, "Seek bar",
            Group{.topic = Topic::BarPlace,
                  .options = kBarPlaces,
                  .chosen = static_cast<std::uint32_t>(edited_.bar_place),
                  .pick = [](LayoutContent& page,
                             std::size_t index) { page.edited_.bar_place = static_cast<BarPlace>(index); },
                  .enabled = timeline},
            "Fit",
            Group{.topic = Topic::BarFit,
                  .options = kBarFits,
                  .chosen = static_cast<std::uint32_t>(edited_.bar_fit),
                  .pick = [](LayoutContent& page,
                             std::size_t index) { page.edited_.bar_fit = static_cast<BarFit>(index); },
                  .enabled = timeline});
    const bool wave = timeline && edited_.bar_look == BarLook::Waveform;
    choices(canvas, "Bar style",
            Group{.topic = Topic::BarLook,
                  .options = kBarLooks,
                  .chosen = static_cast<std::uint32_t>(edited_.bar_look),
                  .pick = [](LayoutContent& page,
                             std::size_t index) { page.edited_.bar_look = static_cast<BarLook>(index); },
                  .enabled = timeline},
            "Ground",
            Group{.topic = Topic::BarGround,
                  .options = kBarGrounds,
                  .chosen = static_cast<std::uint32_t>(edited_.bar_ground),
                  .pick = [](LayoutContent& page,
                             std::size_t index) { page.edited_.bar_ground = static_cast<BarGround>(index); },
                  .enabled = wave});
    stepper(canvas, Topic::WaveHeight, "Wave height", say("{}%", edited_.wave_height), wave,
            [](LayoutContent& page, int direction) {
              page.edited_.wave_height = static_cast<std::uint16_t>(
                  stepped(page.edited_.wave_height, direction, video::layout::kWaveStep,
                          video::layout::kLeastWave, video::layout::kMostWave));
            });
    choice(canvas, "Accent",
           Group{.topic = Topic::Accent,
                 .options = kAccents,
                 .chosen = static_cast<std::uint32_t>(edited_.accent),
                 .pick = [](LayoutContent& page,
                            std::size_t index) { page.edited_.accent = static_cast<AccentFrom>(index); },
                 .enabled = timeline});
    choice(canvas, "Visualizer",
           Group{.topic = Topic::VisualPlace,
                 .options = kVisualPlaces,
                 .chosen = static_cast<std::uint32_t>(edited_.visual_place),
                 .pick =
                     [](LayoutContent& page, std::size_t index) {
                       page.edited_.visual_place = static_cast<video::layout::VisualPlace>(index);
                     },
                 .enabled = true});
    stepper(canvas, Topic::Backdrop, "Backdrop", say("{}%", edited_.ground), edited_.visual_whole(),
            [](LayoutContent& page, int direction) {
              page.edited_.ground = static_cast<std::uint8_t>(stepped(
                  page.edited_.ground, direction, video::layout::kGroundStep, 0, video::layout::kMostGround));
            });
    stepper(canvas, Topic::BandHeight, "Band height", say("{}%", edited_.band_height), edited_.timeline,
            [](LayoutContent& page, int direction) {
              page.edited_.band_height =
                  static_cast<std::uint8_t>(stepped(page.edited_.band_height, direction, 1,
                                                    video::layout::kLeastBand, video::layout::kMostBand));
            });
    help(canvas, 0);
  }

  // How the Timeline's text meets the picture: its color, the edge around its letters, the frost
  // behind each line and badge, and the contrast the frost aims at.
  void text_style(Canvas& canvas) {
    constexpr std::array<std::string_view, 3> kColours{"Auto", "White", "Black"};
    constexpr std::array<std::string_view, 6> kEdges{"Halo", "Shadow", "Soft", "Glow", "Outline", "None"};
    constexpr std::array<std::string_view, 5> kFrosts{"Hug", "Card", "Soft card", "Off", "Panel"};
    constexpr std::array<std::string_view, 2> kContrasts{"Strong", "Light"};
    canvas.heading("Text style");
    const bool timeline = edited_.timeline;
    choices(canvas, "Color",
            Group{.topic = Topic::Colour,
                  .options = kColours,
                  .chosen = static_cast<std::uint32_t>(edited_.colour),
                  .pick = [](LayoutContent& page,
                             std::size_t index) { page.edited_.colour = static_cast<TextColour>(index); },
                  .enabled = timeline},
            "Contrast",
            Group{.topic = Topic::Contrast,
                  .options = kContrasts,
                  .chosen = static_cast<std::uint32_t>(edited_.contrast),
                  .pick = [](LayoutContent& page,
                             std::size_t index) { page.edited_.contrast = static_cast<Contrast>(index); },
                  .enabled = timeline && edited_.frost != Frost::Off});
    choice(canvas, "Edge",
           Group{.topic = Topic::Edge,
                 .options = kEdges,
                 .chosen = static_cast<std::uint32_t>(edited_.edge),
                 .pick = [](LayoutContent& page,
                            std::size_t index) { page.edited_.edge = static_cast<TextEdge>(index); },
                 .enabled = timeline});
    choice(canvas, "Frost",
           Group{.topic = Topic::Frost,
                 .options = kFrosts,
                 .chosen = static_cast<std::uint32_t>(edited_.frost),
                 .pick = [](LayoutContent& page,
                            std::size_t index) { page.edited_.frost = static_cast<Frost>(index); },
                 .enabled = timeline});
    help(canvas, 1);
  }

  // The Timeline's font - the component's own, foobar2000's, or one picked - and its text's sizes:
  // all of them, and each element's own.
  void font(Canvas& canvas) {
    constexpr std::array<std::string_view, 3> kSources{"Plugin", "foobar2000", "Custom"};
    constexpr std::array<std::string_view, video::layout::kUiFonts> kUiFontNames{
        "Default", "Tabs", "Lists", "Playlist", "Status bar", "Console"};
    constexpr std::array<std::string_view, video::layout::kTextElements> kElements{
        "Title", "Artist", "Album", "Track", "Label", "Badges", "Times"};
    canvas.heading("Font");
    const bool timeline = edited_.timeline;
    // The sources, then the family in use.
    {
      const int top = canvas.top();
      const Group sources{.topic = Topic::Font,
                          .options = kSources,
                          .chosen = static_cast<std::uint32_t>(edited_.font),
                          .pick = [](LayoutContent& page,
                                     std::size_t index) { page.choose_font(static_cast<FontSource>(index)); },
                          .enabled = timeline};
      controls::label(canvas, "Font", timeline);
      const int end = pills(canvas, canvas.left() + canvas.labels(), sources);
      const WideLine family(family_shown());
      SetTextColor(canvas.dc(), canvas.theme().dim);
      const RECT place{end + canvas.line(), top, canvas.right(), top + controls::row_height(canvas)};
      draw_line(canvas.dc(), family.data(), family.size(), place,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
      controls::end_row(canvas);
      areas_.push_back(
          Area{.place = RECT{canvas.left(), top, canvas.right(), canvas.top()}, .topic = Topic::Font});
    }
    choice(canvas, "UI font",
           Group{.topic = Topic::UiFont,
                 .options = kUiFontNames,
                 .chosen = static_cast<std::uint32_t>(edited_.ui_font),
                 .pick =
                     [](LayoutContent& page, std::size_t index) {
                       page.edited_.ui_font = static_cast<UiFont>(index);
                       page.edited_.set_family(layout::ui_font_family(page.edited_.ui_font));
                     },
                 .enabled = timeline && edited_.font == FontSource::Foobar});
    // All of the text, then each element: two a row.
    const std::array<Step, video::layout::kTextElements> steps =
        size_steps(std::make_index_sequence<video::layout::kTextElements>{});
    {
      controls::Pair pair(canvas, canvas.line() * kSecondLabelLines);
      stepper(canvas, Topic::TextSize, "Size", say("{}%", edited_.text_sizes.scale), timeline,
              [](LayoutContent& page, int direction) {
                std::uint8_t& scale = page.edited_.text_sizes.scale;
                scale = static_cast<std::uint8_t>(stepped(scale, direction, video::layout::kTextScaleStep,
                                                          video::layout::kLeastTextScale,
                                                          video::layout::kMostTextScale));
              });
      pair.second();
      element_size(canvas, kElements, 0, steps);
    }
    for (std::size_t element = 1; element < kElements.size(); element += 2) {
      controls::Pair pair(canvas, canvas.line() * kSecondLabelLines);
      element_size(canvas, kElements, element, steps);
      pair.second();
      element_size(canvas, kElements, element + 1, steps);
    }
    help(canvas, 2);
  }

  // An element's size stepper (none past the last).
  void element_size(Canvas& canvas, std::span<const std::string_view> names, std::size_t element,
                    std::span<const Step> steps) {
    if (element < names.size()) {
      stepper(canvas, Topic::ElementSize, names[element],
              say("{}", std::lround(edited_.text_sizes.of(static_cast<TextElement>(element)))),
              edited_.timeline, steps[element]);
    }
  }

  // Font's choices: Custom opens the system's font dialog (cancelled: the font as it was).
  void choose_font(FontSource source) {
    if (source == FontSource::Custom) {
      const std::wstring_view shown = edited_.family_name();
      const std::wstring picked =
          layout::pick_family(GetActiveWindow(), shown.empty() ? video::layout::kPluginFont : shown);
      if (!picked.empty()) {
        edited_.font = FontSource::Custom;
        edited_.set_family(picked);
      }
      return;
    }
    edited_.font = source;
    edited_.set_family(source == FontSource::Foobar ? layout::ui_font_family(edited_.ui_font) : L"");
  }

  // The family's name as the page shows it: made again only when the family changes, not each painting.
  std::string_view family_shown() FOC_LIFETIMEBOUND {
    if (shown_for_ != edited_.family) {
      shown_for_ = edited_.family;
      const std::wstring_view family = edited_.family_name();
      shown_ = to_utf8(family.empty() ? video::layout::kPluginFont : family);
    }
    return shown_;
  }

  // One step for each element's size.
  template <std::size_t... Element>
  static std::array<Step, sizeof...(Element)> size_steps(std::index_sequence<Element...> /*all*/) {
    return {[](LayoutContent& page, int direction) {
      std::uint8_t& size = page.edited_.text_sizes.sizes.at(Element);
      size = static_cast<std::uint8_t>(stepped(size, direction, video::layout::kTextSizeStep,
                                               video::layout::kLeastTextSize, video::layout::kMostTextSize));
    }...};
  }

  // The stepper under `where`, if any.
  [[nodiscard]] const Wheel* wheel_at(POINT where) const noexcept {
    const auto found = std::ranges::find_if(
        wheels_, [&where](const Wheel& wheel) { return PtInRect(&wheel.place, where) != FALSE; });
    return found != wheels_.end() ? &*found : nullptr;
  }

  // A value stepped by `step` within its range.
  static std::uint32_t stepped(std::uint32_t value, int direction, std::uint32_t step, std::uint32_t least,
                               std::uint32_t most) {
    const std::int64_t moved =
        static_cast<std::int64_t>(value) + (static_cast<std::int64_t>(direction) * step);
    return static_cast<std::uint32_t>(std::clamp<std::int64_t>(moved, least, most));
  }

  // Overlap a step: past the most, cases come to Shelf (and back from it to the most); flat covers
  // stop at the most.
  static std::uint16_t overlap_stepped(const LayoutContent& page, int direction) {
    using video::layout::kMostOverlap;
    const std::uint32_t was = std::min<std::uint32_t>(page.edited_.overlap, kMostOverlap);
    if (page.edited_.overlap >= video::layout::kShelfOverlap) {
      return direction < 0 ? kMostOverlap : video::layout::kShelfOverlap;
    }
    if (page.edited_.cases && was == kMostOverlap && direction > 0) {
      return video::layout::kShelfOverlap;
    }
    return static_cast<std::uint16_t>(stepped(was, direction, video::layout::kOverlapStep, 0, kMostOverlap));
  }

  // The Timeline's covers: Flat, or Cases - CD jewel cases, drawn on the encoder's graphics card -
  // their size and spacing, how they stack, and the cases' look.
  void covers(Canvas& canvas) {
    constexpr std::array<std::string_view, 2> kStyles{"Flat", "Cases"};
    constexpr std::array<std::string_view, video::layout::fill_edge::kCount> kFillEdges{
        "Soft", "Fade", "Rounded", "Frost", "Shadow"};
    canvas.heading("Covers");
    const bool timeline = edited_.timeline;
    choice(canvas, "Style",
           Group{.topic = Topic::Style,
                 .options = kStyles,
                 .chosen = edited_.cases ? 1U : 0U,
                 .pick = [](LayoutContent& page, std::size_t index) { page.edited_.cases = index == 1; },
                 .enabled = timeline});
    choice(canvas, "Fill edge",
           Group{.topic = Topic::FillEdge,
                 .options = kFillEdges,
                 .chosen = edited_.fill_edge,
                 .pick =
                     [](LayoutContent& page, std::size_t bit) {
                       page.edited_.fill_edge =
                           static_cast<std::uint8_t>(page.edited_.fill_edge ^ (1U << bit));
                     },
                 .enabled = timeline && edited_.place == CoverPlace::Fill,
                 .switches = true});
    stack(canvas, timeline && edited_.columns != 0);
    cases_look(canvas, timeline && edited_.cases);
    help(canvas, 3);
  }

  // The side covers' size, the spaces between them, how they stack.
  void stack(Canvas& canvas, bool sides) {
    constexpr std::uint32_t kSizeStep = 1;
    constexpr std::uint32_t kSpacingStep = 1;
    const int second = canvas.line() * kSecondLabelLines;
    {
      controls::Pair pair(canvas, second);
      stepper(canvas, Topic::CoverSize, "Size", say("{}%", edited_.size), sides,
              [](LayoutContent& page, int direction) {
                page.edited_.size =
                    static_cast<std::uint16_t>(stepped(page.edited_.size, direction, kSizeStep,
                                                       video::layout::kLeastSize, video::layout::kMostSize));
              });
      pair.second();
      const bool shelf = edited_.cases && edited_.overlap >= video::layout::kShelfOverlap;
      stepper(canvas, Topic::Overlap, "Overlap",
              shelf ? say("Shelf")
                    : say("{}%", std::min<std::uint32_t>(edited_.overlap, video::layout::kMostOverlap)),
              sides, [](LayoutContent& page, int direction) {
                page.edited_.overlap = overlap_stepped(page, direction);
              });
    }
    {
      controls::Pair pair(canvas, second);
      stepper(canvas, Topic::Spacing, "Spacing across", say("{}%", edited_.across), sides,
              [](LayoutContent& page, int direction) {
                page.edited_.across = static_cast<std::uint16_t>(
                    stepped(page.edited_.across, direction, kSpacingStep, 0, video::layout::kMostSpacing));
              });
      pair.second();
      stepper(canvas, Topic::Spacing, "Spacing down", say("{}%", edited_.down), sides && edited_.rows > 1,
              [](LayoutContent& page, int direction) {
                page.edited_.down = static_cast<std::uint16_t>(
                    stepped(page.edited_.down, direction, kSpacingStep, 0, video::layout::kMostSpacing));
              });
    }
    {
      controls::Pair pair(canvas, second);
      stepper(canvas, Topic::Scatter, "Scatter", say("{}%", edited_.scatter), sides,
              [](LayoutContent& page, int direction) {
                page.edited_.scatter = static_cast<std::uint16_t>(stepped(page.edited_.scatter, direction,
                                                                          video::layout::kScatterStep, 0,
                                                                          video::layout::kMostScatter));
              });
      pair.second();
      stepper(canvas, Topic::Askew, "Askew", say("{}°", edited_.askew), sides,
              [](LayoutContent& page, int direction) {
                page.edited_.askew = static_cast<std::uint8_t>(
                    stepped(page.edited_.askew, direction, 1, 0, video::layout::kMostAskew));
              });
    }
  }

  // How the covers turn - Perspective for flat ones, Tilt for cases - and the cases' thickness,
  // gloss and motion.
  void cases_look(Canvas& canvas, bool cases) {
    constexpr std::array<std::string_view, 3> kMotions{"Off", "Subtle", "Lively"};
    constexpr std::uint32_t kTenths = 10;
    const bool sides = edited_.timeline && edited_.columns != 0;
    const CaseLook& look = edited_.cases_look;
    const int second = canvas.line() * kSecondLabelLines;
    {
      controls::Pair pair(canvas, second);
      stepper(canvas, Topic::Perspective, "Perspective", say("{}°", edited_.perspective),
              sides && !edited_.cases, [](LayoutContent& page, int direction) {
                page.edited_.perspective = static_cast<std::uint8_t>(
                    stepped(page.edited_.perspective, direction, video::layout::kPerspectiveStep, 0,
                            video::layout::kMostPerspective));
              });
      pair.second();
      stepper(canvas, Topic::Tilt, "Tilt", say("{}°", look.tilt), cases,
              [](LayoutContent& page, int direction) {
                CaseLook& edited = page.edited_.cases_look;
                edited.tilt = stepped(edited.tilt, direction, CaseLook::kTiltStep, 0, CaseLook::kMostTilt);
              });
    }
    {
      controls::Pair pair(canvas, second);
      stepper(canvas, Topic::Thickness, "Thickness",
              say("{}.{} mm", look.thickness / kTenths, look.thickness % kTenths), cases,
              [](LayoutContent& page, int direction) {
                CaseLook& edited = page.edited_.cases_look;
                edited.thickness = stepped(edited.thickness, direction, CaseLook::kThicknessStep,
                                           CaseLook::kLeastThickness, CaseLook::kMostThickness);
              });
      pair.second();
      stepper(canvas, Topic::Gloss, "Gloss", say("{}%", look.gloss), cases,
              [](LayoutContent& page, int direction) {
                CaseLook& edited = page.edited_.cases_look;
                edited.gloss = stepped(edited.gloss, direction, CaseLook::kGlossStep, 0, 100);
              });
    }
    constexpr std::array<std::string_view, 3> kLights{"Off", "With motion", "Always"};
    choice(canvas, "Motion",
           Group{.topic = Topic::Motion,
                 .options = kMotions,
                 .chosen = static_cast<std::uint32_t>(look.liveliness),
                 .pick =
                     [](LayoutContent& page, std::size_t index) {
                       page.edited_.cases_look.liveliness = static_cast<Liveliness>(index);
                     },
                 .enabled = cases});
    choice(canvas, "Visualizer light",
           Group{.topic = Topic::VisualLight,
                 .options = kLights,
                 .chosen = static_cast<std::uint32_t>(look.visual_light),
                 .pick =
                     [](LayoutContent& page, std::size_t index) {
                       page.edited_.cases_look.visual_light = static_cast<VisualLight>(index);
                     },
                 .enabled = cases});
    spines(canvas, cases);
    face_out(canvas, cases && edited_.overlap >= video::layout::kShelfOverlap);
  }

  // At Shelf, the cases facing out: how often, and the condition narrowing them (a dialog).
  void face_out(Canvas& canvas, bool shelf) {
    constexpr std::array<std::string_view, 4> kHowOften{"Never", "Now and then", "Often", "Always"};
    constexpr std::array<std::string_view, 1> kEdit{"Edit"};
    choice(canvas, "Face out",
           Group{.topic = Topic::FaceOut,
                 .options = kHowOften,
                 .chosen = static_cast<std::uint32_t>(edited_.cases_look.face_out),
                 .pick =
                     [](LayoutContent& page, std::size_t index) {
                       page.edited_.cases_look.face_out = static_cast<video::layout::FaceOut>(index);
                     },
                 .enabled = shelf});
    const bool asked = shelf && edited_.cases_look.face_out != video::layout::FaceOut::Never;
    const int top = canvas.top();
    controls::label(canvas, "Face out if", asked);
    const int end =
        pills(canvas, canvas.left() + canvas.labels(),
              Group{.topic = Topic::FaceIf,
                    .options = kEdit,
                    .chosen = 0,
                    .pick = [](LayoutContent& page, std::size_t /*index*/) { page.edit_face_if(); },
                    .enabled = asked,
                    .switches = true});
    const std::string_view condition = edited_.face_condition();
    const WideLine shown(condition.empty() ? std::string_view("(any release)") : condition);
    SetTextColor(canvas.dc(), canvas.theme().dim);
    const RECT place{end + canvas.line(), top, canvas.right(), top + controls::row_height(canvas)};
    draw_line(canvas.dc(), shown.data(), shown.size(), place,
              DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    controls::end_row(canvas);
    areas_.push_back(
        Area{.place = RECT{canvas.left(), top, canvas.right(), canvas.top()}, .topic = Topic::FaceIf});
  }

  // Face out if's dialog (cancelled: as it was).
  void edit_face_if() {
    std::string script(edited_.face_condition());
    if (pages::edit_face_condition(GetActiveWindow(), script)) {
      edited_.set_face_condition(script);
    }
  }

  // The cases' spines: their ground and which way they read; their text's title formatting (a dialog).
  void spines(Canvas& canvas, bool cases) {
    constexpr std::array<std::string_view, 2> kGrounds{"Art", "Plain"};
    constexpr std::array<std::string_view, 2> kReads{"Down", "Up"};
    constexpr std::array<std::string_view, 1> kEdit{"Edit"};
    constexpr std::array<std::string_view, 2> kTrays{"Black", "Clear"};
    const CaseLook& look = edited_.cases_look;
    choice(
        canvas, "Tray",
        Group{.topic = Topic::Tray,
              .options = kTrays,
              .chosen = static_cast<std::uint32_t>(look.tray),
              .pick = [](LayoutContent& page,
                         std::size_t index) { page.edited_.cases_look.tray = static_cast<CaseTray>(index); },
              .enabled = cases});
    choices(canvas, "Spine",
            Group{.topic = Topic::SpineGround,
                  .options = kGrounds,
                  .chosen = static_cast<std::uint32_t>(look.spine_ground),
                  .pick =
                      [](LayoutContent& page, std::size_t index) {
                        page.edited_.cases_look.spine_ground = static_cast<SpineGround>(index);
                      },
                  .enabled = cases},
            "Reads",
            Group{.topic = Topic::SpineReads,
                  .options = kReads,
                  .chosen = static_cast<std::uint32_t>(look.spine_reads),
                  .pick =
                      [](LayoutContent& page, std::size_t index) {
                        page.edited_.cases_look.spine_reads = static_cast<SpineReads>(index);
                      },
                  .enabled = cases});
    const int top = canvas.top();
    controls::label(canvas, "Spine text", cases);
    const int end = pills(canvas, canvas.left() + canvas.labels(),
                          Group{.topic = Topic::SpineText,
                                .options = kEdit,
                                .chosen = 0,
                                .pick = [](LayoutContent& page, std::size_t /*index*/) { page.edit_spine(); },
                                .enabled = cases,
                                .switches = true});
    const WideLine shown(spine_shown());
    SetTextColor(canvas.dc(), canvas.theme().dim);
    const RECT place{end + canvas.line(), top, canvas.right(), top + controls::row_height(canvas)};
    draw_line(canvas.dc(), shown.data(), shown.size(), place,
              DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    controls::end_row(canvas);
    areas_.push_back(
        Area{.place = RECT{canvas.left(), top, canvas.right(), canvas.top()}, .topic = Topic::SpineText});
  }

  // Spine text's dialog (cancelled: as it was).
  void edit_spine() {
    std::array<std::string, video::layout::kSpineParts> scripts;
    for (std::size_t part = 0; part < scripts.size(); ++part) {
      scripts.at(part) = edited_.spine_script(part);
    }
    if (pages::edit_spine_scripts(GetActiveWindow(), scripts)) {
      for (std::size_t part = 0; part < scripts.size(); ++part) {
        edited_.set_spine_script(part, scripts.at(part));
      }
    }
  }

  // The spines' scripts as the page shows them, one after another: made again only when they change.
  std::string_view spine_shown() FOC_LIFETIMEBOUND {
    if (spine_shown_for_ != edited_.spine_scripts) {
      spine_shown_for_ = edited_.spine_scripts;
      spine_shown_.clear();
      for (std::size_t part = 0; part < video::layout::kSpineParts; ++part) {
        spine_shown_ += part == 0 ? "" : "   |   ";
        const std::string_view script = edited_.spine_script(part);
        spine_shown_ += script.empty() ? "(none)" : script;
      }
    }
    return spine_shown_;
  }

  std::vector<Hit> hits_;                      // (its room kept from one painting to the next)
  std::vector<Area> areas_;                    // (likewise)
  std::vector<Wheel> wheels_;                  // (likewise)
  std::optional<RECT> ready_;                  // the stepper shown taking the mouse wheel
  std::array<RECT, 2> ready_places_{};         // wheel_ready's: the one it was, the one it is
  std::array<RECT, kSections> help_places_{};  // each section's help line, as last painted
  Topic hovered_ = Topic::None;                // the row the pointer is over
  Topic changed_ = Topic::None;                // the row last changed
  LayoutChoice kept_;
  LayoutChoice edited_;
  std::array<wchar_t, LayoutChoice::kFamilyRoom> shown_for_{};  // the family shown_ was made for
  std::string shown_ = "Segoe UI";                              // (no family: the component's own)
  std::array<LayoutChoice::Script, video::layout::kSpineParts> spine_shown_for_{};  // spine_shown_'s
  std::string spine_shown_;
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
