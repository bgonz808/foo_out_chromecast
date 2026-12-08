#include "layout_choice.h"

#include <SDK/foobar2000.h>

#include <SDK/configStore.h>

#include <algorithm>
#include <cstdint>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/litany.h"

namespace foc::layout {
namespace {

using video::layout::Arrangement;
using video::layout::CoverPlace;

constexpr const char* kArrangementKey = "foo_out_chromecast.layout.arrangement";
constexpr const char* kBesidePlaceKey = "foo_out_chromecast.layout.beside_place";
constexpr const char* kOverPlaceKey = "foo_out_chromecast.layout.over_place";
constexpr const char* kColumnsKey = "foo_out_chromecast.layout.columns";
constexpr const char* kRowsKey = "foo_out_chromecast.layout.rows";
constexpr const char* kLinesKey = "foo_out_chromecast.layout.lines";
constexpr const char* kCasesKey = "foo_out_chromecast.layout.cases";
constexpr const char* kThicknessKey = "foo_out_chromecast.layout.case_thickness";
constexpr const char* kTiltKey = "foo_out_chromecast.layout.case_tilt";
constexpr const char* kGlossKey = "foo_out_chromecast.layout.case_gloss";
constexpr const char* kLivelinessKey = "foo_out_chromecast.layout.liveliness";

std::int64_t kept(const char* key, std::int64_t fallback, std::int64_t least, std::int64_t most) {
  return std::clamp<std::int64_t>(fb2k::configStore::get()->getConfigInt(key, fallback), least, most);
}

}  // namespace

LayoutChoice default_layout_choice() noexcept {
  return LayoutChoice{};
}

LayoutChoice layout_choice() {
  const LayoutChoice fallback = default_layout_choice();
  constexpr auto kLastArrangement = static_cast<std::int64_t>(Arrangement::Over);
  constexpr auto kLastPlace = static_cast<std::int64_t>(CoverPlace::Fill);
  LayoutChoice choice;
  choice.arrangement = static_cast<Arrangement>(
      kept(kArrangementKey, static_cast<std::int64_t>(fallback.arrangement), 0, kLastArrangement));
  choice.beside_place = static_cast<CoverPlace>(
      kept(kBesidePlaceKey, static_cast<std::int64_t>(fallback.beside_place), 0, kLastPlace));
  choice.over_place = static_cast<CoverPlace>(
      kept(kOverPlaceKey, static_cast<std::int64_t>(fallback.over_place), 0, kLastPlace));
  choice.columns =
      static_cast<std::uint32_t>(kept(kColumnsKey, fallback.columns, 0, video::layout::kMostColumns));
  choice.rows = static_cast<std::uint32_t>(kept(kRowsKey, fallback.rows, 1, video::layout::kMostRows));
  choice.lines = static_cast<std::uint32_t>(kept(kLinesKey, fallback.lines, 0, video::layout::kAllLines));
  choice.cases = kept(kCasesKey, fallback.cases ? 1 : 0, 0, 1) != 0;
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
  store->setConfigInt(kArrangementKey, static_cast<std::int64_t>(choice.arrangement));
  store->setConfigInt(kBesidePlaceKey, static_cast<std::int64_t>(choice.beside_place));
  store->setConfigInt(kOverPlaceKey, static_cast<std::int64_t>(choice.over_place));
  store->setConfigInt(kColumnsKey, choice.columns);
  store->setConfigInt(kRowsKey, choice.rows);
  store->setConfigInt(kLinesKey, choice.lines);
  store->setConfigInt(kCasesKey, choice.cases ? 1 : 0);
  store->setConfigInt(kThicknessKey, choice.cases_look.thickness);
  store->setConfigInt(kTiltKey, choice.cases_look.tilt);
  store->setConfigInt(kGlossKey, choice.cases_look.gloss);
  store->setConfigInt(kLivelinessKey, static_cast<std::int64_t>(choice.cases_look.liveliness));
}

}  // namespace foc::layout
