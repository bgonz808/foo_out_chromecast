// What a visualizer gets when nothing was chosen for it (core/video/host/visualizer_defaults.h):
// Faster for MilkDrop's presets (projectM, MilkDrop 2), as the Codec page for the rest; the
// sizes' pixel budgets; kept values out of range taken as none.
#include "core/video/host/draw_scale.h"
#include "core/video/host/visualizer_defaults.h"
#include "testing.h"

namespace {

using foc::video::budget_kilopixels;
using foc::video::default_speed;
using foc::video::VisualizerSize;
using foc::video::VisualizerSpeed;

FOC_TEST(milkdrop_presets_are_faster_by_default_the_rest_as_the_codec_page) {
  FOC_CHECK(default_speed("foo_vis_projectm") == VisualizerSpeed::Faster);
  FOC_CHECK(default_speed("foo_vis_milk2") == VisualizerSpeed::Faster);
  FOC_CHECK(default_speed("foo_vis_spectrum_analyzer") == VisualizerSpeed::AsCodec);
  FOC_CHECK(default_speed("foo_ui_std") == VisualizerSpeed::AsCodec);
  FOC_CHECK(foc::video::whole_by_default("foo_vis_projectm") &&
            foc::video::whole_by_default("foo_vis_milk2"));
  FOC_CHECK(!foc::video::whole_by_default("foo_vis_spectrum_analyzer") && !foc::video::whole_by_default(""));
  FOC_CHECK(default_speed("") == VisualizerSpeed::AsCodec);
  // (Names as the guard keeps them: lower case, no ".dll" - another spelling is another name.)
  FOC_CHECK(default_speed("foo_vis_projectM") == VisualizerSpeed::AsCodec);
}

FOC_TEST(a_size_is_drawn_within_its_pictures_pixels) {
  FOC_CHECK(budget_kilopixels(VisualizerSize::Whole) == 0);
  FOC_CHECK(budget_kilopixels(VisualizerSize::Within1440p) == foc::video::k1440pKilopixels);
  FOC_CHECK(budget_kilopixels(VisualizerSize::Within1080p) == foc::video::k1080pKilopixels);
  FOC_CHECK(budget_kilopixels(VisualizerSize::Within720p) == foc::video::k720pKilopixels);
  FOC_CHECK(foc::video::valid_speed(0) && foc::video::valid_speed(3) && !foc::video::valid_speed(4) &&
            !foc::video::valid_speed(-1));
  FOC_CHECK(foc::video::valid_size(4) && !foc::video::valid_size(5));
  FOC_CHECK(budget_kilopixels(VisualizerSize::Auto) == 0);  // (Auto starts whole)
}

}  // namespace
