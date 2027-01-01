#include "layout_choice.h"

#include <SDK/foobar2000.h>

#include <SDK/configStore.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "core/net.h"
#include "core/video/layout/art_accent.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/case_motion.h"
#include "core/video/layout/case_spacing.h"
#include "core/video/layout/case_thickness.h"
#include "core/video/layout/case_view.h"
#include "core/video/layout/cover_stack.h"
#include "core/video/layout/jewel_case.h"
#include "core/video/layout/litany.h"
#include "core/video/layout/text_look.h"

namespace foc::layout {
namespace {

using video::layout::Arrangement;
using video::layout::CoverPlace;

constexpr const char* kTimelineKey = "foo_out_chromecast.layout.timeline";
constexpr const char* kTextOverKey = "foo_out_chromecast.layout.text_over";
constexpr const char* kPlaceKey = "foo_out_chromecast.layout.cover_place";
// As kept by 0.0.105 and 0.0.106 (C2, C3: an arrangement, each with its own place): read while
// the keys above are not kept yet, deleted where they are saved.
constexpr const char* kArrangementKey = "foo_out_chromecast.layout.arrangement";
constexpr const char* kBesidePlaceKey = "foo_out_chromecast.layout.beside_place";
constexpr const char* kOverPlaceKey = "foo_out_chromecast.layout.over_place";
constexpr std::int64_t kNotKept = -1;
constexpr const char* kColumnsKey = "foo_out_chromecast.layout.columns";
constexpr const char* kRowsKey = "foo_out_chromecast.layout.rows";
constexpr const char* kLinesKey = "foo_out_chromecast.layout.lines";
constexpr const char* kCasesKey = "foo_out_chromecast.layout.cases";
constexpr const char* kThicknessKey = "foo_out_chromecast.layout.case_thickness";
constexpr const char* kTiltKey = "foo_out_chromecast.layout.case_tilt";
constexpr const char* kGlossKey = "foo_out_chromecast.layout.case_gloss";
constexpr const char* kLivelinessKey = "foo_out_chromecast.layout.liveliness";
constexpr const char* kSizeKey = "foo_out_chromecast.layout.cover_size";
constexpr const char* kAcrossKey = "foo_out_chromecast.layout.spacing_across";
constexpr const char* kDownKey = "foo_out_chromecast.layout.spacing_down";
constexpr const char* kColourKey = "foo_out_chromecast.layout.text_color";
constexpr const char* kEdgeKey = "foo_out_chromecast.layout.text_edge";
constexpr const char* kFrostKey = "foo_out_chromecast.layout.text_frost";
constexpr const char* kContrastKey = "foo_out_chromecast.layout.text_contrast";
constexpr const char* kBarPlaceKey = "foo_out_chromecast.layout.bar_place";
constexpr const char* kBarFitKey = "foo_out_chromecast.layout.bar_fit";
constexpr const char* kBarLookKey = "foo_out_chromecast.layout.bar_look";
constexpr const char* kBarGroundKey = "foo_out_chromecast.layout.bar_ground";
constexpr const char* kWaveHeightKey = "foo_out_chromecast.layout.wave_height";
constexpr const char* kAccentKey = "foo_out_chromecast.layout.accent";
constexpr const char* kFillEdgeKey = "foo_out_chromecast.layout.fill_edge";
constexpr const char* kOverlapKey = "foo_out_chromecast.layout.cover_overlap";
constexpr const char* kScatterKey = "foo_out_chromecast.layout.cover_scatter";
constexpr const char* kAskewKey = "foo_out_chromecast.layout.cover_askew";
constexpr const char* kPerspectiveKey = "foo_out_chromecast.layout.cover_perspective";
constexpr const char* kVisualPlaceKey = "foo_out_chromecast.layout.visual_place";
constexpr const char* kGroundKey = "foo_out_chromecast.layout.ground";
constexpr const char* kBandHeightKey = "foo_out_chromecast.layout.band_height";
constexpr const char* kFontKey = "foo_out_chromecast.layout.font";
constexpr const char* kUiFontKey = "foo_out_chromecast.layout.ui_font";
// The families (strings): the one picked, and foobar2000's chosen one as last found (layout_font.h).
constexpr const char* kPickedFamilyKey = "foo_out_chromecast.layout.font_picked";
constexpr const char* kUiFamilyKey = "foo_out_chromecast.layout.font_ui_family";
constexpr const char* kTextScaleKey = "foo_out_chromecast.layout.text_scale";
// Each element's size, by TextElement.
constexpr std::array<const char*, video::layout::kTextElements> kSizeKeys{
    "foo_out_chromecast.layout.size_title", "foo_out_chromecast.layout.size_artist",
    "foo_out_chromecast.layout.size_album", "foo_out_chromecast.layout.size_track",
    "foo_out_chromecast.layout.size_label", "foo_out_chromecast.layout.size_badges",
    "foo_out_chromecast.layout.size_times"};
// The spines': which way they read, their ground, each part's title formatting (strings).
constexpr const char* kSpineReadsKey = "foo_out_chromecast.layout.spine_reads";
constexpr const char* kSpineGroundKey = "foo_out_chromecast.layout.spine_ground";
constexpr const char* kTrayKey = "foo_out_chromecast.layout.case_tray";
constexpr const char* kVisualLightKey = "foo_out_chromecast.layout.visual_light";
constexpr const char* kShadowScaleKey = "foo_out_chromecast.layout.shadow_scale";  // (unlisted)
constexpr const char* kFaceOutKey = "foo_out_chromecast.layout.face_out";
constexpr const char* kFaceIfKey = "foo_out_chromecast.layout.face_out_if";
constexpr std::array<const char*, video::layout::kSpineParts> kSpineScriptKeys{
    "foo_out_chromecast.layout.spine_start", "foo_out_chromecast.layout.spine_middle",
    "foo_out_chromecast.layout.spine_end"};
// Every key save_layout_choice writes (layout_keys).
constexpr std::array<const char*, 54> kKeys{kFontKey,
                                            kUiFontKey,
                                            kPickedFamilyKey,
                                            kUiFamilyKey,
                                            kTextScaleKey,
                                            kSizeKeys[0],
                                            kSizeKeys[1],
                                            kSizeKeys[2],
                                            kSizeKeys[3],
                                            kSizeKeys[4],
                                            kSizeKeys[5],
                                            kSizeKeys[6],
                                            kTimelineKey,
                                            kTextOverKey,
                                            kPlaceKey,
                                            kColumnsKey,
                                            kRowsKey,
                                            kLinesKey,
                                            kCasesKey,
                                            kThicknessKey,
                                            kTiltKey,
                                            kGlossKey,
                                            kLivelinessKey,
                                            kSizeKey,
                                            kAcrossKey,
                                            kDownKey,
                                            kColourKey,
                                            kEdgeKey,
                                            kFrostKey,
                                            kContrastKey,
                                            kBarPlaceKey,
                                            kBarFitKey,
                                            kAccentKey,
                                            kFillEdgeKey,
                                            kOverlapKey,
                                            kScatterKey,
                                            kAskewKey,
                                            kPerspectiveKey,
                                            kVisualPlaceKey,
                                            kGroundKey,
                                            kBandHeightKey,
                                            kBarLookKey,
                                            kBarGroundKey,
                                            kWaveHeightKey,
                                            kSpineReadsKey,
                                            kSpineGroundKey,
                                            kSpineScriptKeys[0],
                                            kSpineScriptKeys[1],
                                            kSpineScriptKeys[2],
                                            kTrayKey,
                                            kVisualLightKey,
                                            kShadowScaleKey,
                                            kFaceOutKey,
                                            kFaceIfKey};

std::int64_t kept(const char* key, std::int64_t fallback, std::int64_t least, std::int64_t most) {
  return std::clamp<std::int64_t>(fb2k::configStore::get()->getConfigInt(key, fallback), least, most);
}

// A kept choice of an enum whose last value is `last`.
template <typename Enum>
Enum kept_enum(const char* key, Enum fallback, Enum last) {
  return static_cast<Enum>(
      kept(key, static_cast<std::int64_t>(fallback), 0, static_cast<std::int64_t>(last)));
}

}  // namespace

std::span<const char* const> layout_keys() noexcept {
  return kKeys;
}

video::layout::BandShape LayoutChoice::shape() const noexcept {
  video::layout::BandShape made{
      .arrangement = arrangement(),
      .place = place,
      .bar_place = bar_place,
      .bar_fit = bar_fit,
      .bar_look = bar_look,
      .columns = columns,
      .rows = rows,
      .size = size,
      .across = across,
      .down = down,
      .overlap = overlap,
      .times = text_sizes.share(video::layout::TextElement::Times),
      .wave = static_cast<float>(wave_height) / static_cast<float>(video::layout::kUsualWave),
      .band = static_cast<float>(band_height) / static_cast<float>(video::layout::kUsualBand)};
  if (timeline && cases) {
    // The cases at rest as the Cases style sets them (case_style.cpp's place): the thinnest, turned as
    // the tilt and the stack's overlap turn them, askew as far as they lean.
    constexpr float kTenths = 10.0F;
    video::layout::CaseShape case_shape;
    case_shape.thickness =
        static_cast<float>(video::layout::case_thickness(cases_look.thickness, 0)) / kTenths;
    const video::layout::StackLook stack = video::layout::stack_look(overlap, 0, askew, 0);
    const float tilt = static_cast<float>(cases_look.tilt) * video::layout::kRadiansPerDegree;
    video::layout::CasePose rest =
        video::layout::rest_pose(video::layout::stack_turn(tilt, stack.overlap), false);
    rest.roll = stack.askew;
    made.cases = true;
    if (overlap >= video::layout::kShelfOverlap) {  // (Shelf: two of them touching, a column apart)
      made.shelf = video::layout::shelf_share(
          video::layout::RowCase{.thickness = case_shape.thickness, .turn = rest.turn}, case_shape.width);
    }
    made.seen = video::layout::seen_share(case_shape, rest, made);
  }
  return made;
}

LayoutChoice default_layout_choice() noexcept {
  return LayoutChoice{};
}

LayoutChoice layout_choice() {
  const LayoutChoice fallback = default_layout_choice();
  constexpr auto kLastArrangement = static_cast<std::int64_t>(Arrangement::Over);
  constexpr auto kLastPlace = static_cast<std::int64_t>(CoverPlace::Fill);
  LayoutChoice choice;
  if (fb2k::configStore::get()->getConfigInt(kTimelineKey, kNotKept) == kNotKept) {
    // As kept before: C2 is the Timeline with its text beside the cover, C3 with its text over
    // it; each kept its own place - the one chosen comes along.
    const auto arrangement = static_cast<Arrangement>(kept(kArrangementKey, 0, 0, kLastArrangement));
    choice.timeline = arrangement != Arrangement::Classic;
    choice.text_over = arrangement == Arrangement::Over;
    choice.place = static_cast<CoverPlace>(
        choice.text_over ? kept(kOverPlaceKey, static_cast<std::int64_t>(CoverPlace::Fill), 0, kLastPlace)
                         : kept(kBesidePlaceKey, static_cast<std::int64_t>(fallback.place), 0, kLastPlace));
  } else {
    choice.timeline = kept(kTimelineKey, 0, 0, 1) != 0;
    choice.text_over = kept(kTextOverKey, fallback.text_over ? 1 : 0, 0, 1) != 0;
    choice.place =
        static_cast<CoverPlace>(kept(kPlaceKey, static_cast<std::int64_t>(fallback.place), 0, kLastPlace));
  }
  choice.columns =
      static_cast<std::uint32_t>(kept(kColumnsKey, fallback.columns, 0, video::layout::kMostColumns));
  choice.rows = static_cast<std::uint32_t>(kept(kRowsKey, fallback.rows, 1, video::layout::kMostRows));
  choice.lines = static_cast<std::uint16_t>(kept(kLinesKey, fallback.lines, 0, video::layout::kAllLines));
  choice.cases = kept(kCasesKey, fallback.cases ? 1 : 0, 0, 1) != 0;
  choice.colour = kept_enum(kColourKey, fallback.colour, video::layout::TextColour::Black);
  choice.edge = kept_enum(kEdgeKey, fallback.edge, video::layout::TextEdge::None);
  choice.frost = kept_enum(kFrostKey, fallback.frost, video::layout::Frost::Panel);
  choice.contrast = kept_enum(kContrastKey, fallback.contrast, video::layout::Contrast::Light);
  choice.bar_place = kept_enum(kBarPlaceKey, fallback.bar_place, video::layout::BarPlace::Top);
  choice.bar_fit = kept_enum(kBarFitKey, fallback.bar_fit, video::layout::BarFit::Padded);
  choice.bar_look = kept_enum(kBarLookKey, fallback.bar_look, video::layout::BarLook::Waveform);
  choice.bar_ground = kept_enum(kBarGroundKey, fallback.bar_ground, video::layout::BarGround::Drop);
  choice.wave_height = static_cast<std::uint16_t>(
      kept(kWaveHeightKey, fallback.wave_height, video::layout::kLeastWave, video::layout::kMostWave));
  choice.accent = kept_enum(kAccentKey, fallback.accent, video::layout::AccentFrom::Theme);
  choice.fill_edge =
      static_cast<std::uint8_t>(kept(kFillEdgeKey, fallback.fill_edge, 0, video::layout::fill_edge::kAll));
  choice.overlap =
      static_cast<std::uint16_t>(kept(kOverlapKey, fallback.overlap, 0, video::layout::kShelfOverlap));
  choice.scatter =
      static_cast<std::uint16_t>(kept(kScatterKey, fallback.scatter, 0, video::layout::kMostScatter));
  choice.askew = static_cast<std::uint8_t>(kept(kAskewKey, fallback.askew, 0, video::layout::kMostAskew));
  choice.perspective = static_cast<std::uint8_t>(
      kept(kPerspectiveKey, fallback.perspective, 0, video::layout::kMostPerspective));
  choice.visual_place = kept_enum(kVisualPlaceKey, fallback.visual_place, video::layout::VisualPlace::Whole);
  choice.ground = static_cast<std::uint8_t>(kept(kGroundKey, fallback.ground, 0, video::layout::kMostGround));
  choice.band_height = static_cast<std::uint8_t>(
      kept(kBandHeightKey, fallback.band_height, video::layout::kLeastBand, video::layout::kMostBand));
  choice.font = kept_enum(kFontKey, fallback.font, video::layout::FontSource::Custom);
  choice.ui_font = kept_enum(kUiFontKey, fallback.ui_font, video::layout::UiFont::Console);
  if (choice.font != video::layout::FontSource::Plugin) {
    const char* key = choice.font == video::layout::FontSource::Custom ? kPickedFamilyKey : kUiFamilyKey;
    choice.set_family(to_wide(fb2k::configStore::get()->getConfigString(key, "")->c_str()));
  }
  video::layout::TextSizes& sizes = choice.text_sizes;
  sizes.scale =
      static_cast<std::uint8_t>(kept(kTextScaleKey, fallback.text_sizes.scale, video::layout::kLeastTextScale,
                                     video::layout::kMostTextScale));
  for (std::size_t element = 0; element < sizes.sizes.size(); ++element) {
    sizes.sizes.at(element) =
        static_cast<std::uint8_t>(kept(kSizeKeys.at(element), fallback.text_sizes.sizes.at(element),
                                       video::layout::kLeastTextSize, video::layout::kMostTextSize));
  }
  choice.size = static_cast<std::uint16_t>(
      kept(kSizeKey, fallback.size, video::layout::kLeastSize, video::layout::kMostSize));
  choice.across =
      static_cast<std::uint16_t>(kept(kAcrossKey, fallback.across, 0, video::layout::kMostSpacing));
  choice.down = static_cast<std::uint16_t>(kept(kDownKey, fallback.down, 0, video::layout::kMostSpacing));
  CaseLook& look = choice.cases_look;
  look.thickness = static_cast<std::uint32_t>(kept(kThicknessKey, fallback.cases_look.thickness,
                                                   CaseLook::kLeastThickness, CaseLook::kMostThickness));
  look.tilt = static_cast<std::uint32_t>(kept(kTiltKey, fallback.cases_look.tilt, 0, CaseLook::kMostTilt));
  look.gloss = static_cast<std::uint32_t>(kept(kGlossKey, fallback.cases_look.gloss, 0, 100));
  constexpr auto kLastLiveliness = static_cast<std::int64_t>(video::layout::Liveliness::Lively);
  look.liveliness = static_cast<video::layout::Liveliness>(
      kept(kLivelinessKey, static_cast<std::int64_t>(fallback.cases_look.liveliness), 0, kLastLiveliness));
  look.spine_reads =
      kept_enum(kSpineReadsKey, fallback.cases_look.spine_reads, video::layout::SpineReads::Up);
  look.spine_ground =
      kept_enum(kSpineGroundKey, fallback.cases_look.spine_ground, video::layout::SpineGround::Plain);
  look.tray = kept_enum(kTrayKey, fallback.cases_look.tray, video::layout::CaseTray::Clear);
  look.visual_light =
      kept_enum(kVisualLightKey, fallback.cases_look.visual_light, video::layout::VisualLight::Always);
  look.face_out = kept_enum(kFaceOutKey, fallback.cases_look.face_out, video::layout::FaceOut::Always);
  constexpr std::int64_t kMostShadowScale = 4;
  look.shadow_scale = static_cast<std::uint32_t>(kept(kShadowScaleKey, 0, 0, kMostShadowScale));
  for (std::size_t part = 0; part < kSpineScriptKeys.size(); ++part) {
    choice.set_spine_script(part, fb2k::configStore::get()
                                      ->getConfigString(kSpineScriptKeys.at(part),
                                                        std::string(fallback.spine_script(part)).c_str())
                                      ->c_str());
  }
  choice.set_face_condition(fb2k::configStore::get()
                                ->getConfigString(kFaceIfKey, std::string(fallback.face_condition()).c_str())
                                ->c_str());
  return choice;
}

void save_layout_choice(const LayoutChoice& choice) {
  const auto store = fb2k::configStore::get();
  store->setConfigInt(kTimelineKey, choice.timeline ? 1 : 0);
  store->setConfigInt(kTextOverKey, choice.text_over ? 1 : 0);
  store->setConfigInt(kPlaceKey, static_cast<std::int64_t>(choice.place));
  store->deleteConfigInt(kArrangementKey);
  store->deleteConfigInt(kBesidePlaceKey);
  store->deleteConfigInt(kOverPlaceKey);
  store->setConfigInt(kColumnsKey, choice.columns);
  store->setConfigInt(kRowsKey, choice.rows);
  store->setConfigInt(kLinesKey, choice.lines);
  store->setConfigInt(kCasesKey, choice.cases ? 1 : 0);
  store->setConfigInt(kColourKey, static_cast<std::int64_t>(choice.colour));
  store->setConfigInt(kEdgeKey, static_cast<std::int64_t>(choice.edge));
  store->setConfigInt(kFrostKey, static_cast<std::int64_t>(choice.frost));
  store->setConfigInt(kContrastKey, static_cast<std::int64_t>(choice.contrast));
  store->setConfigInt(kBarPlaceKey, static_cast<std::int64_t>(choice.bar_place));
  store->setConfigInt(kBarFitKey, static_cast<std::int64_t>(choice.bar_fit));
  store->setConfigInt(kBarLookKey, static_cast<std::int64_t>(choice.bar_look));
  store->setConfigInt(kBarGroundKey, static_cast<std::int64_t>(choice.bar_ground));
  store->setConfigInt(kWaveHeightKey, choice.wave_height);
  store->setConfigInt(kAccentKey, static_cast<std::int64_t>(choice.accent));
  store->setConfigInt(kFillEdgeKey, choice.fill_edge);
  store->setConfigInt(kOverlapKey, choice.overlap);
  store->setConfigInt(kScatterKey, choice.scatter);
  store->setConfigInt(kAskewKey, choice.askew);
  store->setConfigInt(kPerspectiveKey, choice.perspective);
  store->setConfigInt(kVisualPlaceKey, static_cast<std::int64_t>(choice.visual_place));
  store->setConfigInt(kGroundKey, choice.ground);
  store->setConfigInt(kBandHeightKey, choice.band_height);
  store->setConfigInt(kFontKey, static_cast<std::int64_t>(choice.font));
  store->setConfigInt(kUiFontKey, static_cast<std::int64_t>(choice.ui_font));
  // (The other family is kept: picking foobar2000's font, then one's own again, finds it.)
  if (choice.font != video::layout::FontSource::Plugin) {
    const char* key = choice.font == video::layout::FontSource::Custom ? kPickedFamilyKey : kUiFamilyKey;
    store->setConfigString(key, to_utf8(choice.family_name()).c_str());
  }
  store->setConfigInt(kTextScaleKey, choice.text_sizes.scale);
  for (std::size_t element = 0; element < kSizeKeys.size(); ++element) {
    store->setConfigInt(kSizeKeys.at(element), choice.text_sizes.sizes.at(element));
  }
  store->setConfigInt(kSizeKey, choice.size);
  store->setConfigInt(kAcrossKey, choice.across);
  store->setConfigInt(kDownKey, choice.down);
  store->setConfigInt(kThicknessKey, choice.cases_look.thickness);
  store->setConfigInt(kTiltKey, choice.cases_look.tilt);
  store->setConfigInt(kGlossKey, choice.cases_look.gloss);
  store->setConfigInt(kLivelinessKey, static_cast<std::int64_t>(choice.cases_look.liveliness));
  store->setConfigInt(kSpineReadsKey, static_cast<std::int64_t>(choice.cases_look.spine_reads));
  store->setConfigInt(kSpineGroundKey, static_cast<std::int64_t>(choice.cases_look.spine_ground));
  store->setConfigInt(kTrayKey, static_cast<std::int64_t>(choice.cases_look.tray));
  store->setConfigInt(kVisualLightKey, static_cast<std::int64_t>(choice.cases_look.visual_light));
  store->setConfigInt(kFaceOutKey, static_cast<std::int64_t>(choice.cases_look.face_out));
  store->setConfigString(kFaceIfKey, std::string(choice.face_condition()).c_str());
  for (std::size_t part = 0; part < kSpineScriptKeys.size(); ++part) {
    store->setConfigString(kSpineScriptKeys.at(part), std::string(choice.spine_script(part)).c_str());
  }
}

}  // namespace foc::layout
