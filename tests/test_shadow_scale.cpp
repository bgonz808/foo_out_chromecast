// How coarse the case shadows are drawn (core/video/layout/shadow_scale.h): coarser when the band
// takes more than its share of the frame, finer after a calm when the estimate leaves room, back at
// once when the finer step tried is too much (and a longer calm before the next).
#include <cstddef>
#include <cstdint>
#include <optional>

#include "core/video/layout/shadow_scale.h"
#include "testing.h"

namespace {

using foc::video::layout::ShadowScale;

constexpr std::uint32_t kShare = 4000;  // a 2160p60 frame's quarter, about

// A window of the same timed bands; the change it brought, if any.
std::optional<ShadowScale::Change> window(ShadowScale& scale, std::uint32_t band, std::uint32_t shadows) {
  std::optional<ShadowScale::Change> change;
  for (std::size_t at = 0; at < ShadowScale::kWindow; ++at) {
    if (const auto made = scale.sample(band, shadows, kShare); made) {
      change = made;
    }
  }
  return change;
}

FOC_TEST(shadow_scale_starts_fine_and_stays_while_under_the_share) {
  ShadowScale scale;
  FOC_CHECK(scale.scale() == 1);
  for (int at = 0; at < 20; ++at) {
    FOC_CHECK(!window(scale, 2000, 600).has_value());
  }
  FOC_CHECK(scale.scale() == 1);
}

FOC_TEST(shadow_scale_coarser_when_over_judged_by_the_median) {
  ShadowScale scale;
  // (One spike in a window is not over.)
  for (std::size_t at = 0; at + 1 < ShadowScale::kWindow; ++at) {
    FOC_CHECK(!scale.sample(2000, 600, kShare).has_value());
  }
  FOC_CHECK(!scale.sample(9000, 600, kShare).has_value());
  const auto change = window(scale, 5000, 1600);
  FOC_CHECK(change.has_value() && change->scale == 2 && change->why == ShadowScale::Why::Over &&
            change->band_us == 5000 && change->shadows_us == 1600);
  const auto coarsest = window(scale, 4500, 400);
  FOC_CHECK(coarsest.has_value() && coarsest->scale == 4);
  FOC_CHECK(!window(scale, 4500, 100).has_value());  // (as coarse as they go)
  FOC_CHECK(scale.scale() == 4);
}

FOC_TEST(shadow_scale_finer_after_a_calm_only_with_room) {
  ShadowScale scale;
  (void)window(scale, 5000, 1600);
  FOC_CHECK(scale.scale() == 2);
  // Under the share, but a step finer would be 2600 - 400 + 1600 = 3800: over 75 % of it.
  for (std::uint32_t at = 0; at < ShadowScale::kCalmWindows * 3; ++at) {
    FOC_CHECK(!window(scale, 2600, 400).has_value());
  }
  // Room: 2000 - 200 + 800 = 2600, under 3000. After a calm.
  for (std::uint32_t at = 0; at + 1 < ShadowScale::kCalmWindows; ++at) {
    FOC_CHECK(!window(scale, 2000, 200).has_value());
  }
  const auto change = window(scale, 2000, 200);
  FOC_CHECK(change.has_value() && change->scale == 1 && change->why == ShadowScale::Why::Room);
}

FOC_TEST(shadow_scale_backs_down_and_waits_longer_but_tries_again) {
  ShadowScale scale;
  (void)window(scale, 5000, 1600);
  for (std::uint32_t at = 0; at < ShadowScale::kCalmWindows; ++at) {
    (void)window(scale, 2000, 200);
  }
  FOC_CHECK(scale.scale() == 1);
  const auto back = window(scale, 4200, 800);
  FOC_CHECK(back.has_value() && back->scale == 2 && back->why == ShadowScale::Why::BackDown);
  // The next calm is twice as long.
  for (std::uint32_t at = 0; at + 1 < 2 * ShadowScale::kCalmWindows; ++at) {
    FOC_CHECK(!window(scale, 2000, 200).has_value());
  }
  const auto again = window(scale, 2000, 200);
  FOC_CHECK(again.has_value() && again->scale == 1);
  // A whole calm at the finer step: it stays; over after that is plain Over, not a back down.
  for (std::uint32_t at = 0; at < 2 * ShadowScale::kCalmWindows; ++at) {
    FOC_CHECK(!window(scale, 1500, 200).has_value());
  }
  const auto over = window(scale, 4200, 800);
  FOC_CHECK(over.has_value() && over->why == ShadowScale::Why::Over);
}

FOC_TEST(shadow_scale_fixed_never_changes) {
  ShadowScale scale = ShadowScale::fixed_at(2);
  FOC_CHECK(scale.fixed() && scale.scale() == 2);
  FOC_CHECK(!window(scale, 9000, 3000).has_value());
  FOC_CHECK(ShadowScale::fixed_at(9).scale() == 4);
}

FOC_TEST(shadow_scale_finest_by_the_fade_and_never_finer) {
  // A buffer pixel at most an eighth of the shadow's fade.
  FOC_CHECK(ShadowScale::finest_for(10.0F) == 1);
  FOC_CHECK(ShadowScale::finest_for(16.0F) == 2);
  FOC_CHECK(ShadowScale::finest_for(31.0F) == 2);
  FOC_CHECK(ShadowScale::finest_for(32.0F) == 4);
  FOC_CHECK(ShadowScale::finest_for(500.0F) == 4);
  ShadowScale scale = ShadowScale::from(2);
  FOC_CHECK(scale.scale() == 2 && !scale.fixed());
  const auto over = window(scale, 5000, 1600);
  FOC_CHECK(over.has_value() && over->scale == 4);
  for (std::uint32_t at = 0; at < 4 * ShadowScale::kCalmWindows; ++at) {
    (void)window(scale, 500, 50);
  }
  FOC_CHECK(scale.scale() == 2);  // (room enough for 1, but not finer than the fade asks)
}

}  // namespace
