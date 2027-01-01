// The cast picture's layout as chosen on Render > Layout: Now playing (the default: the cover and
// six lines under the visualizer) or the Timeline (layout C: the releases played before and to come
// along the bottom, the current cover and its text in the middle) - its grids, the current cover's
// place, the text beside it or over it, the lines; the text's color, edge, frost and contrast, its
// font and sizes; the seek bar's place; the side covers' size and spacing; and how the covers are drawn: Flat
// or as Cases (CD jewel cases: their thickness, tilt, gloss and motion). Kept in foobar2000's configuration
// store; read where a picture's composer is made (any thread).
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "core/attributes.h"
#include "core/video/layout/art_accent.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/case_light.h"
#include "core/video/layout/case_motion.h"
#include "core/video/layout/face_out.h"
#include "core/video/layout/jewel_case.h"
#include "core/video/layout/litany.h"
#include "core/video/layout/spine.h"
#include "core/video/layout/text_look.h"

namespace foc::layout {

// The jewel cases' own settings (the Cases style), with their ranges.
struct CaseLook {
  static constexpr std::uint32_t kLeastThickness = 44;  // tenths of a millimetre
  static constexpr std::uint32_t kMostThickness = 304;
  static constexpr std::uint32_t kThicknessStep = 5;
  static constexpr std::uint32_t kMostTilt = 40;  // degrees
  static constexpr std::uint32_t kTiltStep = 1;
  static constexpr std::uint32_t kGlossStep = 5;        // percent
  static constexpr std::uint32_t kRealThickness = 104;  // a real jewel case's 10.4 mm
  static constexpr std::uint32_t kSlightTilt = 20;
  static constexpr std::uint32_t kSomeGloss = 60;
  std::uint32_t thickness = kRealThickness;
  std::uint32_t tilt = kSlightTilt;
  std::uint32_t gloss = kSomeGloss;
  // Motion. Off until the encoder's cost of a moving band is measured.
  video::layout::Liveliness liveliness = video::layout::Liveliness::Off;
  // The visualizer's light on the cases (core/video/layout/case_light.h).
  video::layout::VisualLight visual_light = video::layout::VisualLight::WithMotion;
  // The spines: which way their text reads, their ground (core/video/layout/spine.h).
  video::layout::SpineReads spine_reads = video::layout::SpineReads::Down;
  video::layout::SpineGround spine_ground = video::layout::SpineGround::Art;
  video::layout::CaseTray tray = video::layout::CaseTray::Black;
  // At Shelf, which releases' cases face out (face_out.h): how often; LayoutChoice::face_condition
  // narrows them.
  video::layout::FaceOut face_out = video::layout::FaceOut::Never;
  // The shadows' buffer: a pixel to this many of the picture's each way (1, 2, 4); 0: as the card keeps
  // up. Unlisted (foo_out_chromecast.layout.shadow_scale): a test aid.
  std::uint32_t shadow_scale = 0;
  friend bool operator==(const CaseLook&, const CaseLook&) = default;
};

struct LayoutChoice {
  CaseLook cases_look;
  bool timeline = false;   // the Timeline; else Now playing
  bool text_over = false;  // the Timeline's text over the current cover; else beside it
  // Where the current cover is in the Timeline's middle (Fill: the text over it whatever
  // text_over says - core/video/layout/band_grid.h).
  video::layout::CoverPlace place = video::layout::CoverPlace::Left;
  // The covers as CD jewel cases; else flat.
  bool cases = false;
  // How the Timeline's text meets the picture under it (text_look.h).
  video::layout::TextColour colour = video::layout::TextColour::Auto;
  video::layout::TextEdge edge = video::layout::TextEdge::Halo;
  video::layout::Frost frost = video::layout::Frost::Hug;
  video::layout::Contrast contrast = video::layout::Contrast::Strong;
  // The Timeline's seek bar and times: along the picture's bottom or top, tight or padded.
  video::layout::BarPlace bar_place = video::layout::BarPlace::Bottom;
  video::layout::BarFit bar_fit = video::layout::BarFit::Tight;
  video::layout::BarLook bar_look = video::layout::BarLook::Bar;
  video::layout::BarGround bar_ground = video::layout::BarGround::Keep;
  // The seek bar's and the badges' accent: the cover's (art_accent.h), or foobar2000's.
  video::layout::AccentFrom accent = video::layout::AccentFrom::Art;
  // The Fill cover's edge (band_grid.h's fill_edge, a mask).
  std::uint8_t fill_edge = video::layout::fill_edge::kRounded;
  // The covers beside: turned in the picture's plane, and away toward the current cover (degrees).
  std::uint8_t askew = 0;
  std::uint8_t perspective = 0;
  // The visualizer in its own place, or the whole picture under the layout - whose grounds then cover
  // it by this share (percent).
  video::layout::VisualPlace visual_place = video::layout::VisualPlace::Own;
  std::uint8_t ground = video::layout::kUsualGround;
  // The Timeline's band: its height, percent of the picture's (band_grid.h).
  std::uint8_t band_height = video::layout::kUsualBand;
  // The text's font: whose, which of foobar2000's (text_look.h), and its family as found
  // (`family`: empty for the component's own, Segoe UI); each element's size.
  video::layout::FontSource font = video::layout::FontSource::Plugin;
  video::layout::UiFont ui_font = video::layout::UiFont::Default;
  video::layout::TextSizes text_sizes;
  // The side covers' size and the spaces between them, percent (band_grid.h); the lines shown, a
  // mask of video::layout::Line; how much each cover hides of the next, and how loosely they lie
  // (percent). (Here, after the one-byte members and the 2 bytes that even them out.)
  std::uint16_t size = video::layout::kMostSize;
  std::uint16_t across = video::layout::kUsualAcross;
  std::uint16_t down = video::layout::kUsualDown;
  std::uint16_t lines = static_cast<std::uint16_t>(video::layout::kAllLines);
  std::uint16_t overlap = 0;
  std::uint16_t scatter = 0;
  std::uint16_t wave_height = video::layout::kUsualWave;
  std::uint32_t columns = 2;
  std::uint32_t rows = 2;
  static constexpr std::size_t kFamilyRoom = 32;  // a family's name and its end (GDI's LF_FACESIZE)
  std::array<wchar_t, kFamilyRoom> family{};
  // The spines' text: each part's title formatting (UTF-8, ended; empty: none), the Cases' own.
  static constexpr std::size_t kScriptRoom = 256;
  using Script = std::array<char, kScriptRoom>;
  std::array<Script, video::layout::kSpineParts> spine_scripts = default_scripts();
  // The Shelf's Face out condition: title formatting (UTF-8, ended; empty: none, every release may).
  Script face_if{};
  friend bool operator==(const LayoutChoice&, const LayoutChoice&) = default;

  [[nodiscard]] std::string_view face_condition() const noexcept FOC_LIFETIMEBOUND { return face_if.data(); }
  void set_face_condition(std::string_view script) noexcept { face_if = held(script); }
  // Whether some cases may face out: Cases at Shelf, Face out set.
  [[nodiscard]] bool facing_shown() const noexcept {
    return cases && overlap >= video::layout::kShelfOverlap &&
           cases_look.face_out != video::layout::FaceOut::Never;
  }

  [[nodiscard]] std::string_view spine_script(std::size_t part) const noexcept FOC_LIFETIMEBOUND {
    return spine_scripts.at(part).data();
  }
  // (Cut to the room there is.)
  void set_spine_script(std::size_t part, std::string_view script) noexcept {
    spine_scripts.at(part) = held(script);
  }
  // (Cut where a character begins: UTF-8's following bytes are 10xxxxxx.)
  [[nodiscard]] static constexpr Script held(std::string_view script) noexcept {
    constexpr unsigned kFollowingMask = 0xC0U;
    constexpr unsigned kFollowing = 0x80U;
    Script made{};
    std::size_t kept = std::min(script.size(), made.size() - 1);
    while (kept > 0 && kept < script.size() &&
           (static_cast<unsigned char>(script[kept]) & kFollowingMask) == kFollowing) {
      --kept;
    }
    std::copy_n(script.begin(), kept, made.begin());
    return made;
  }
  [[nodiscard]] static constexpr std::array<Script, video::layout::kSpineParts> default_scripts() noexcept {
    std::array<Script, video::layout::kSpineParts> made{};
    for (std::size_t part = 0; part < made.size(); ++part) {
      made.at(part) = held(video::layout::kSpineScripts.at(part));
    }
    return made;
  }

  [[nodiscard]] std::wstring_view family_name() const noexcept FOC_LIFETIMEBOUND { return family.data(); }
  // (Cut to the room there is.)
  void set_family(std::wstring_view name) noexcept {
    family.fill(L'\0');
    name.copy(family.data(), std::min(name.size(), family.size() - 1));
  }

  [[nodiscard]] bool layout_c() const noexcept { return timeline; }
  // The visualizer is the whole picture, the layout laid over it.
  [[nodiscard]] bool visual_whole() const noexcept {
    return visual_place == video::layout::VisualPlace::Whole;
  }
  // The geometry's arrangement (band_grid.h): Classic for Now playing; Beside or Over for the
  // Timeline, as its text is.
  [[nodiscard]] video::layout::Arrangement arrangement() const noexcept {
    if (!timeline) {
      return video::layout::Arrangement::Classic;
    }
    return text_over ? video::layout::Arrangement::Over : video::layout::Arrangement::Beside;
  }
  // The text over the cover: chosen, or the cover filling the middle.
  [[nodiscard]] bool text_on_cover() const noexcept {
    return text_over || place == video::layout::CoverPlace::Fill;
  }
  // The geometry's shape: the Cases' slots as tall as their cases are seen (band_grid.h's BandShape).
  [[nodiscard]] video::layout::BandShape shape() const noexcept;
};
// Its fields', 2 bytes after CaseLook's six one-byte choices and 2 after its own one-byte members
// (x86's too).
inline constexpr std::size_t kLayoutChoiceBytes = 1164;
static_assert(sizeof(LayoutChoice) == kLayoutChoiceBytes);

[[nodiscard]] LayoutChoice layout_choice();  // as kept
[[nodiscard]] LayoutChoice default_layout_choice() noexcept;
void save_layout_choice(const LayoutChoice& choice);
// The configuration keys the layout is kept under: to be told when it changes (configStore's
// addNotify), wherever it was changed - Render > Layout, the preview's menu.
[[nodiscard]] std::span<const char* const> layout_keys() noexcept;

}  // namespace foc::layout
