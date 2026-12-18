// The Fill cover's opacity (core/video/layout/fill_mask.h): rounded corners, a feathered edge, a
// fade toward the left.
#include "core/video/layout/fill_mask.h"
#include "testing.h"

namespace {

using foc::video::layout::fill_alpha;
using foc::video::layout::FillMask;

constexpr float kWidth = 1000.0F;
constexpr float kHeight = 400.0F;

FOC_TEST(fill_mask_hard_square_is_whole) {
  const FillMask hard{};
  FOC_CHECK(fill_alpha(500.0F, 200.0F, kWidth, kHeight, hard) > 0.99F);
  FOC_CHECK(fill_alpha(0.5F, 0.5F, kWidth, kHeight, hard) > 0.99F);  // its very corner
  FOC_CHECK(fill_alpha(kWidth - 0.5F, 200.0F, kWidth, kHeight, hard) > 0.99F);
  FOC_CHECK(fill_alpha(-2.0F, 200.0F, kWidth, kHeight, hard) < 0.01F);  // outside
  FOC_CHECK(fill_alpha(5.0F, 5.0F, 0.0F, kHeight, hard) == 0.0F);       // no box
}

FOC_TEST(fill_mask_rounds_the_corners) {
  const FillMask rounded{.round = 24.0F};
  FOC_CHECK(fill_alpha(1.0F, 1.0F, kWidth, kHeight, rounded) < 0.01F);    // cut away
  FOC_CHECK(fill_alpha(24.0F, 24.0F, kWidth, kHeight, rounded) > 0.99F);  // the radius's middle
  FOC_CHECK(fill_alpha(500.0F, 0.5F, kWidth, kHeight, rounded) > 0.99F);  // a side, away from corners
}

FOC_TEST(fill_mask_feathers_and_fades) {
  const FillMask soft{.feather = 36.0F, .round = 24.0F};
  FOC_CHECK(fill_alpha(500.0F, 0.5F, kWidth, kHeight, soft) < 0.05F);  // the edge: clear
  FOC_CHECK(fill_alpha(500.0F, 18.0F, kWidth, kHeight, soft) > 0.3F &&
            fill_alpha(500.0F, 18.0F, kWidth, kHeight, soft) < 0.7F);   // halfway in: about half
  FOC_CHECK(fill_alpha(500.0F, 40.0F, kWidth, kHeight, soft) > 0.99F);  // past the feather: whole
  const FillMask faded{.feather = 36.0F, .round = 24.0F, .fade = true};
  const float left = fill_alpha(60.0F, 200.0F, kWidth, kHeight, faded);
  const float middle = fill_alpha(400.0F, 200.0F, kWidth, kHeight, faded);
  const float right = fill_alpha(900.0F, 200.0F, kWidth, kHeight, faded);
  FOC_CHECK(left < 0.3F && left < middle && middle < right && right > 0.99F);
  // Faded to nothing (the frost's sharp art: only the blurred shows at the far left).
  const FillMask gone{.feather = 36.0F, .fade = true, .fade_least = 0.0F};
  FOC_CHECK(fill_alpha(4.0F, 200.0F, kWidth, kHeight, gone) < 0.01F);
}

}  // namespace
