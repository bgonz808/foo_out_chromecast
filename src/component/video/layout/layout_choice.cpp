#include "layout_choice.h"

#include <SDK/foobar2000.h>

#include <SDK/configStore.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/litany.h"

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
// Every key save_layout_choice writes (layout_keys).
constexpr std::array<const char*, 14> kKeys{
    kTimelineKey,  kTextOverKey, kPlaceKey, kColumnsKey,    kRowsKey, kLinesKey,  kCasesKey,
    kThicknessKey, kTiltKey,     kGlossKey, kLivelinessKey, kSizeKey, kAcrossKey, kDownKey};

std::int64_t kept(const char* key, std::int64_t fallback, std::int64_t least, std::int64_t most) {
  return std::clamp<std::int64_t>(fb2k::configStore::get()->getConfigInt(key, fallback), least, most);
}

}  // namespace

std::span<const char* const> layout_keys() noexcept {
  return kKeys;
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
  choice.lines = static_cast<std::uint32_t>(kept(kLinesKey, fallback.lines, 0, video::layout::kAllLines));
  choice.cases = kept(kCasesKey, fallback.cases ? 1 : 0, 0, 1) != 0;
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
  store->setConfigInt(kSizeKey, choice.size);
  store->setConfigInt(kAcrossKey, choice.across);
  store->setConfigInt(kDownKey, choice.down);
  store->setConfigInt(kThicknessKey, choice.cases_look.thickness);
  store->setConfigInt(kTiltKey, choice.cases_look.tilt);
  store->setConfigInt(kGlossKey, choice.cases_look.gloss);
  store->setConfigInt(kLivelinessKey, static_cast<std::int64_t>(choice.cases_look.liveliness));
}

}  // namespace foc::layout
