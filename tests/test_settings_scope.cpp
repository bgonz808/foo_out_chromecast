// What a change of the cast's settings needs (component/settings_scope.h), and the field count that
// makes the build fail when a setting has no scope (core/meta/field_count.h).
#include "component/settings_scope.h"

#include <cstdint>

#include "core/meta/field_count.h"
#include "testing.h"

namespace {

using foc::settings::picture_scope;
using foc::settings::PictureFormat;
using foc::settings::RateShed;
using foc::settings::Scope;
using foc::settings::sound_scope;
using foc::settings::SoundFormat;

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
  FOC_CHECK(foc::meta::field_count<SoundFormat>() == foc::settings::scope_table::kSound.size());
}

FOC_TEST(scope_sound_the_least_a_change_needs) {
  // (Auto: lossless in long blocks, as Off, until its controller comes. Fixed blocks first.)
  const SoundFormat kept = [] {
    SoundFormat format;
    format.variable_blocks = false;
    return format;
  }();
  FOC_CHECK(sound_scope(kept, kept) == Scope::None);
  SoundFormat changed = kept;
  changed.shed_deepest = 6;  // nothing sheds: nothing uses it
  changed.shed_shaped = false;
  changed.shed_top_hz = 14000;
  changed.variable_blocks = true;
  FOC_CHECK(sound_scope(kept, changed) == Scope::None);
  changed = kept;
  changed.rate_shed = RateShed::Off;
  FOC_CHECK(sound_scope(kept, changed) == Scope::None);
  changed.attenuation_db = 6;  // a gain
  FOC_CHECK(sound_scope(kept, changed) == Scope::Retune);

  SoundFormat forced = kept;
  forced.rate_shed = RateShed::Force;
  FOC_CHECK(sound_scope(kept, forced) == Scope::Stream);  // into short blocks
  FOC_CHECK(sound_scope(forced, kept) == Scope::Stream);
  changed = forced;
  changed.shed_deepest = 6;
  FOC_CHECK(sound_scope(forced, changed) == Scope::Retune);
  changed.shed_shaped = false;
  changed.shed_follows = false;
  changed.shed_top_hz = 12000;
  FOC_CHECK(sound_scope(forced, changed) == Scope::Retune);
  changed.variable_blocks = true;
  FOC_CHECK(sound_scope(forced, changed) == Scope::Stream);

  // Variable blocks kept: into and out of shedding within the stream.
  SoundFormat variable = kept;
  variable.variable_blocks = true;
  changed = variable;
  changed.rate_shed = RateShed::Force;
  FOC_CHECK(sound_scope(variable, changed) == Scope::Retune);
  FOC_CHECK(sound_scope(changed, variable) == Scope::Retune);
  FOC_CHECK(sound_scope(kept, changed) == Scope::Stream);  // (fixed blocks before: a new stream)

  for (const auto& change : {+[](SoundFormat& format) { format.flac = false; },
                             +[](SoundFormat& format) { format.sixteen_bits = true; },
                             +[](SoundFormat& format) { format.sample_rate = 48000; }}) {
    changed = forced;
    change(changed);
    FOC_CHECK(sound_scope(forced, changed) == Scope::Stream);
  }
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
  PictureFormat text = kept;  // the Timeline's text style
  text.layout_choice.colour = foc::video::layout::TextColour::Black;
  FOC_CHECK(picture_scope(kept, text) == Scope::Composer);
  text = kept;
  text.layout_choice.edge = foc::video::layout::TextEdge::Shadow;
  FOC_CHECK(picture_scope(kept, text) == Scope::Composer);
  text = kept;
  text.layout_choice.frost = foc::video::layout::Frost::Card;
  FOC_CHECK(picture_scope(kept, text) == Scope::Composer);
  text = kept;
  text.layout_choice.contrast = foc::video::layout::Contrast::Light;
  FOC_CHECK(picture_scope(kept, text) == Scope::Composer);
  PictureFormat bar = kept;  // the seek bar moved: the visualizer's place with it
  bar.layout_choice.bar_place = foc::video::layout::BarPlace::Top;
  FOC_CHECK(picture_scope(kept, bar) == Scope::Composer);
  bar = kept;
  bar.layout_choice.bar_fit = foc::video::layout::BarFit::Padded;
  FOC_CHECK(picture_scope(kept, bar) == Scope::Composer);
  bar = kept;
  bar.layout_choice.bar_place = foc::video::layout::BarPlace::Middle;
  FOC_CHECK(picture_scope(kept, bar) == Scope::Composer);
  bar = kept;  // the accent, the Fill cover's edge, the covers' stack
  bar.layout_choice.accent = foc::video::layout::AccentFrom::Theme;
  FOC_CHECK(picture_scope(kept, bar) == Scope::Composer);
  PictureFormat covers = kept;
  covers.layout_choice.fill_edge = foc::video::layout::fill_edge::kSoft;
  FOC_CHECK(picture_scope(kept, covers) == Scope::Composer);
  covers = kept;
  covers.layout_choice.overlap = 40;
  FOC_CHECK(picture_scope(kept, covers) == Scope::Composer);
  covers = kept;
  covers.layout_choice.scatter = 30;
  FOC_CHECK(picture_scope(kept, covers) == Scope::Composer);
  covers = kept;
  covers.layout_choice.askew = 5;
  FOC_CHECK(picture_scope(kept, covers) == Scope::Composer);
  covers = kept;
  covers.layout_choice.perspective = 30;
  FOC_CHECK(picture_scope(kept, covers) == Scope::Composer);
  PictureFormat font = kept;  // the text's font and sizes
  font.layout_choice.font = foc::video::layout::FontSource::Custom;
  font.layout_choice.set_family(L"Bahnschrift");
  FOC_CHECK(picture_scope(kept, font) == Scope::Composer);
  font = kept;
  font.layout_choice.text_sizes.scale = 120;
  FOC_CHECK(picture_scope(kept, font) == Scope::Composer);
  font = kept;
  font.layout_choice.text_sizes.sizes.at(0) = 60;
  FOC_CHECK(picture_scope(kept, font) == Scope::Composer);

  PictureFormat bitrate = kept;
  bitrate.kbps = kept.kbps + 1000;
  FOC_CHECK(picture_scope(kept, bitrate) == Scope::Encoder);

  PictureFormat size = kept;
  size.height = 2160;
  FOC_CHECK(picture_scope(kept, size) == Scope::Stream);
}

FOC_TEST(scope_a_capped_quality_takes_its_bitrate_and_quality_as_it_goes) {
  PictureFormat kept{};
  kept.rate = foc::settings::PictureRate::CappedQuality;
  PictureFormat changed = kept;
  changed.kbps = kept.kbps + 1000;
  FOC_CHECK(picture_scope(kept, changed) == Scope::Retune);
  changed = kept;
  changed.quality = kept.quality + 10;
  FOC_CHECK(picture_scope(kept, changed) == Scope::Retune);
  // Into or out of it, or in any other mode: the encoder's, a new stream.
  changed.rate = foc::settings::PictureRate::Quality;
  FOC_CHECK(picture_scope(kept, changed) == Scope::Encoder);
  PictureFormat constant{};
  constant.rate = foc::settings::PictureRate::Constant;
  changed = constant;
  changed.kbps = constant.kbps + 1000;
  FOC_CHECK(picture_scope(constant, changed) == Scope::Encoder);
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
