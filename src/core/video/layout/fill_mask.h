// The Fill cover's opacity across its box (layout C, the current cover filling the middle): its
// corners rounded, its edge feathered inward, and faded toward its left (where the text begins).
// Made into a mask once per size and look (flat_style.h). Pure, unit tested.
#pragma once

namespace foc::video::layout {

inline constexpr float kFadeLeast = 0.18F;  // the fade's opacity left at the far left

struct FillMask {
  float feather = 0.0F;           // how far in the edge reaches full opacity (pixels); 0: a hard edge
  float round = 0.0F;             // the corners' radius (pixels)
  bool fade = false;              // fading toward the left...
  float fade_least = kFadeLeast;  // ...to this at the far left
};

// The opacity (0-1) at (`across`, `down`) of a `width` x `height` box (pixels, from its top left).
[[nodiscard]] float fill_alpha(float across, float down, float width, float height,
                               const FillMask& mask) noexcept;

}  // namespace foc::video::layout
