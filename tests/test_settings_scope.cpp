// What a change of the cast picture's settings needs (component/settings_scope.h), and the field
// count that makes the build fail when a setting has no scope (core/meta/field_count.h).
#include "component/settings_scope.h"

#include <cstdint>

#include "core/meta/field_count.h"
#include "testing.h"

namespace {

using foc::settings::picture_scope;
using foc::settings::PictureFormat;
using foc::settings::Scope;

struct ThreeFields {
  int one = 0;
  bool two = false;
  float three = 0.0F;
};
struct Nested {
  ThreeFields inner;  // one field, however many it has
  std::uint8_t last = 0;
};

FOC_TEST(scope_fields_are_counted_at_the_top_only) {
  static_assert(foc::meta::field_count<ThreeFields>() == 3);
  static_assert(foc::meta::field_count<Nested>() == 2);
  FOC_CHECK(foc::meta::field_count<PictureFormat>() == foc::settings::scope_table::kPicture.size());
}

FOC_TEST(scope_the_least_a_change_needs) {
  const PictureFormat kept{};
  FOC_CHECK(picture_scope(kept, kept) == Scope::None);

  PictureFormat drawing = kept;
  drawing.draw_fps = 30;
  FOC_CHECK(picture_scope(kept, drawing) == Scope::Retune);

  PictureFormat layout = kept;
  layout.layout_choice.timeline = true;
  FOC_CHECK(picture_scope(kept, layout) == Scope::Composer);
  layout.layout_choice.cases_look.gloss = 0;  // (the cases' look is the layout's too)
  FOC_CHECK(picture_scope(kept, layout) == Scope::Composer);

  PictureFormat bitrate = kept;
  bitrate.kbps = kept.kbps + 1000;
  FOC_CHECK(picture_scope(kept, bitrate) == Scope::Encoder);

  PictureFormat size = kept;
  size.height = 2160;
  FOC_CHECK(picture_scope(kept, size) == Scope::Stream);
}

FOC_TEST(scope_the_most_of_several_changes) {
  const PictureFormat kept{};
  PictureFormat several = kept;
  several.draw_fps = 30;
  several.layout_choice.rows = 3;
  FOC_CHECK(picture_scope(kept, several) == Scope::Composer);
  several.speed = foc::settings::PictureSpeed::Better;
  FOC_CHECK(picture_scope(kept, several) == Scope::Encoder);
  several.hevc = !kept.hevc;
  FOC_CHECK(picture_scope(kept, several) == Scope::Stream);
}

}  // namespace
