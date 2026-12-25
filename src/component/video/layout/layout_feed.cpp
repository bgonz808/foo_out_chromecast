#include "layout_feed.h"

#include <SDK/foobar2000.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string_view>
#include <utility>

#include "component/video/compose/layout_painter.h"
#include "component/video/video_board.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/litany.h"

namespace foc::layout {
namespace {

// The fields, as title-formatting scripts, in the order of video::layout::Field. Square brackets:
// empty when the track has none.
constexpr std::array<const char*, video::layout::kFields> kFieldScripts{"[%title%]",
                                                                        "[%artist%]",
                                                                        "[%album%]",
                                                                        "[%date%]",
                                                                        "[%album artist%]",
                                                                        "[%tracknumber%]",
                                                                        "[%totaltracks%]",
                                                                        "[%discnumber%]",
                                                                        "[%totaldiscs%]",
                                                                        "[%genre%]",
                                                                        "[$if2(%label%,%publisher%)]",
                                                                        "[$if2(%catalognumber%,%catalog%)]",
                                                                        "[%codec%]",
                                                                        "[%__bitspersample%]",
                                                                        "[%samplerate%]",
                                                                        "[%bitrate%]",
                                                                        "[%__channels%]"};

// The cases' title formatting: the spines', and the Face out condition where it is asked (read at
// every overlap: Shelf in or out changes no text).
BandWorker::CaseScripts case_scripts(const LayoutChoice& choice) {
  return BandWorker::CaseScripts{std::string(choice.spine_script(0)), std::string(choice.spine_script(1)),
                                 std::string(choice.spine_script(2)),
                                 choice.cases && choice.cases_look.face_out != video::layout::FaceOut::Never
                                     ? std::string(choice.face_condition())
                                     : std::string()};
}

// A slot's covers are decoded at its size in pixels, in steps of 16, at least 64.
UINT cover_side(float cell, float scale) {
  constexpr float kStep = 16.0F;
  constexpr float kLeast = 64.0F;
  return static_cast<UINT>(std::max(kLeast, std::ceil((cell * scale) / kStep) * kStep));
}

}  // namespace

void LayoutFeed::retune(const LayoutChoice& choice, float scale, CastComposer& composer) {
  if (choice.lines != lines_) {
    lines_ = choice.lines;
    video::layout::assemble(fields_, lines_, litany_);
    composer.set_litany(litany_);
  }
  const video::layout::BandGeometry geometry = video::layout::band_geometry(choice.shape());
  band_.reshape(geometry.slots, cover_side(geometry.cell, scale), choice.cases, case_scripts(choice));
}

LayoutFeed::LayoutFeed(const LayoutChoice& choice, float scale)
    : band_(video::layout::band_geometry(choice.shape()).slots,
            cover_side(video::layout::band_geometry(choice.shape()).cell, scale), choice.cases,
            case_scripts(choice)),
      lines_(choice.lines) {
  for (std::size_t index = 0; index < kFieldScripts.size(); ++index) {
    titleformat_compiler::get()->compile_safe(scripts_.at(index), kFieldScripts.at(index));
  }
}

void LayoutFeed::learn(const metadb_handle_ptr& track, CastComposer& composer) {
  for (std::size_t index = 0; index < scripts_.size(); ++index) {
    pfc::string8 text;
    if (track.is_valid() && scripts_.at(index).is_valid()) {
      track->format_title(nullptr, text, scripts_.at(index), nullptr);
    }
    fields_.at(index) = wide(std::string_view(text.c_str(), text.length()));
  }
  video::layout::assemble(fields_, lines_, litany_);
  composer.set_litany(litany_);
  learned_at_ = std::chrono::steady_clock::now();
  told_ = false;
  band_.ask(track);
}

bool LayoutFeed::take(CastComposer& composer) {
  if (!band_.take(plan_)) {
    return false;
  }
  const auto handing = std::chrono::steady_clock::now();
  composer.set_band(plan_);
  if (!std::exchange(told_, true)) {
    const auto now = std::chrono::steady_clock::now();
    const auto ms = [](std::chrono::steady_clock::duration time) {
      return std::chrono::duration<double, std::milli>(time).count();
    };
    VideoBoard::instance().add_event(
        std::format("Band: on the card {:.0f} ms after its track ({:.1f} ms in the composer)",
                    ms(now - learned_at_), ms(now - handing)));
  }
  // On the card now: the pixels and text in memory go (the band worker keeps none either).
  plan_.current.reset();
  for (SlotCover& slot : plan_.history) {
    slot.pixels.reset();
    slot.text.reset();
  }
  for (SlotCover& slot : plan_.next) {
    slot.pixels.reset();
    slot.text.reset();
  }
  return true;
}

}  // namespace foc::layout
