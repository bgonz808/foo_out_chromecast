// What a change of the layout reaches of a running picture (component/video/layout/layout_scope.h), and
// which size of a kept cover serves a slot (core/video/layout/kept_side.h).
#include "component/video/layout/layout_scope.h"

#include <array>
#include <cstdint>
#include <optional>

#include "core/meta/field_count.h"
#include "core/video/layout/kept_side.h"
#include "testing.h"

namespace {

namespace part = foc::layout::part;
using foc::layout::in_place;
using foc::layout::layout_parts;
using foc::layout::LayoutChoice;
using foc::video::layout::kept_side;
using foc::video::layout::KeptSide;

FOC_TEST(layout_scope_every_field_is_counted) {
  FOC_CHECK(foc::meta::field_count<LayoutChoice>() == foc::layout::layout_table::kLayout.size());
  FOC_CHECK(foc::meta::field_count<foc::layout::CaseLook>() == foc::layout::layout_table::kCase.size());
}

FOC_TEST(layout_scope_a_slight_change_is_taken_in_place) {
  const LayoutChoice kept{};
  FOC_CHECK(layout_parts(kept, kept) == part::kNone);

  LayoutChoice angle = kept;  // (the user's case: one angle, changed slightly)
  angle.cases_look.tilt = kept.cases_look.tilt + 2;
  FOC_CHECK(in_place(layout_parts(kept, angle)));
  FOC_CHECK((layout_parts(kept, angle) & part::kInlays) == 0);  // nothing redrawn but the poses
  FOC_CHECK((layout_parts(kept, angle) & part::kShape) == 0);   // the current cover stays as given
  angle = kept;
  angle.scatter = static_cast<std::uint16_t>(kept.scatter + 10);
  FOC_CHECK(in_place(layout_parts(kept, angle)));
  angle = kept;
  angle.perspective = static_cast<std::uint8_t>(kept.perspective + 5);
  FOC_CHECK(in_place(layout_parts(kept, angle)));

  LayoutChoice gloss = kept;  // read as it draws
  gloss.cases_look.gloss = kept.cases_look.gloss / 2;
  FOC_CHECK(layout_parts(kept, gloss) == part::kDrawn);

  LayoutChoice thick = kept;  // the cases' meshes and inlays, in place
  thick.cases_look.thickness = kept.cases_look.thickness + 10;
  FOC_CHECK(in_place(layout_parts(kept, thick)));
  FOC_CHECK((layout_parts(kept, thick) & part::kCases) != 0);
  FOC_CHECK((layout_parts(kept, thick) & part::kInlays) != 0);

  LayoutChoice size = kept;  // the slots' size: their places (the covers' size follows them)
  size.size = static_cast<std::uint16_t>(kept.size - 10);
  FOC_CHECK(in_place(layout_parts(kept, size)));
  FOC_CHECK((layout_parts(kept, size) & part::kPlaces) != 0);
  FOC_CHECK((layout_parts(kept, size) & part::kShape) != 0);

  LayoutChoice spine = kept;  // the releases' text read again
  spine.cases_look.spine_reads = kept.cases_look.spine_reads == foc::video::layout::SpineReads::Down
                                     ? foc::video::layout::SpineReads::Up
                                     : foc::video::layout::SpineReads::Down;
  FOC_CHECK(in_place(layout_parts(kept, spine)));
  FOC_CHECK((layout_parts(kept, spine) & part::kInlays) != 0);
}

FOC_TEST(layout_scope_another_style_or_layout_is_made_again) {
  const LayoutChoice kept{};
  LayoutChoice style = kept;
  style.cases = !kept.cases;
  FOC_CHECK(!in_place(layout_parts(kept, style)));
  LayoutChoice timeline = kept;
  timeline.timeline = !kept.timeline;
  FOC_CHECK(!in_place(layout_parts(kept, timeline)));
  // (Two changes at once: the most either needs.)
  style.cases_look.gloss = kept.cases_look.gloss / 2;
  FOC_CHECK(!in_place(layout_parts(kept, style)));
}

// The visualizer as the whole picture is another kind of picture (a layer over it): made again. How
// much of it the layout's backdrop hides is only drawn.
FOC_TEST(layout_scope_the_visualizer_under_the_layout_is_made_again) {
  const LayoutChoice kept{};
  LayoutChoice whole = kept;
  whole.visual_place = foc::video::layout::VisualPlace::Whole;
  FOC_CHECK(!in_place(layout_parts(kept, whole)));
  LayoutChoice thinner = whole;
  thinner.ground = 0;
  FOC_CHECK(layout_parts(whole, thinner) == part::kDrawn);
}

FOC_TEST(kept_side_serves_as_it_is_or_nearest) {
  FOC_CHECK(!kept_side(std::array<std::uint32_t, 0>{}, 256).has_value());
  FOC_CHECK(!kept_side(std::array<std::uint32_t, 3>{0, 0, 0}, 256).has_value());

  // The same size, or larger by a quarter at most: as it is (the smallest that serves).
  std::optional<KeptSide> found = kept_side(std::array<std::uint32_t, 3>{0, 512, 256}, 256);
  FOC_CHECK(found.has_value() && found->index == 2 && found->serves);
  found = kept_side(std::array<std::uint32_t, 2>{512, 320}, 256);
  FOC_CHECK(found.has_value() && found->index == 1 && found->serves);
  // One that serves beats one nearer that does not.
  found = kept_side(std::array<std::uint32_t, 2>{240, 320}, 256);
  FOC_CHECK(found.has_value() && found->index == 1 && found->serves);

  // Smaller, or larger by more: the nearest for now, by ratio either way.
  found = kept_side(std::array<std::uint32_t, 1>{336}, 256);
  FOC_CHECK(found.has_value() && found->index == 0 && !found->serves);
  found = kept_side(std::array<std::uint32_t, 2>{128, 1024}, 256);  // half against four times
  FOC_CHECK(found.has_value() && found->index == 0 && !found->serves);
  found = kept_side(std::array<std::uint32_t, 2>{40, 250}, 100);  // a tie: the sharper
  FOC_CHECK(found.has_value() && found->index == 1 && !found->serves);
}

}  // namespace
