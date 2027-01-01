// What a visualizer gets for the cast when nothing was chosen for it on the Visualizers page
// (Render > Visualizers): the encoder's speed, and the size it is drawn at.
//
// Speed: as the Codec page, except for the visualizers whose pictures are known to hold the
// encoder up - MilkDrop's presets (projectM, MilkDrop 2) draw dense, fine-grained feedback
// pictures, and Intel's HEVC encoder spends ~125 ms a frame on them at Better, 59-101 ms at
// Balanced, under 2 ms at Faster (measured 2026-12-07, projectM at 2160p60; the user: "force
// to Faster, on just those two plugins by default now as a backstop"). Faster by default for
// them; the page says why, and any choice made there stands.
//
// Size: whole (its place), or within the pixels of a 1440p, 1080p or 720p picture - the
// same shape, never under half a side (draw_scale.h's drawn_within), scaled up into its
// place by the conversion.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>
#include <utility>

#include "core/video/host/draw_scale.h"

namespace foc::video {

enum class VisualizerSpeed : std::uint8_t { AsCodec, Faster, Balanced, Better };
// Auto: the size follows how it keeps up (draw_scale.h); the others are pegged. (Auto last: the
// numbers kept before it came stay what they were.)
enum class VisualizerSize : std::uint8_t { Whole, Within1440p, Within1080p, Within720p, Auto };

inline constexpr std::size_t kVisualizerSpeeds = 4;
inline constexpr std::size_t kVisualizerSizes = 5;

// The components (their DLL's name, lower case, without ".dll") Faster by default.
inline constexpr std::array<std::string_view, 2> kFasterByDefault{"foo_vis_projectm", "foo_vis_milk2"};

[[nodiscard]] constexpr VisualizerSpeed default_speed(std::string_view component) noexcept {
  return std::ranges::find(kFasterByDefault, component) != kFasterByDefault.end() ? VisualizerSpeed::Faster
                                                                                  : VisualizerSpeed::AsCodec;
}

// The components whose visualizers are the whole picture unless chosen otherwise, the layout laid over
// them: the ones made to fill a screen.
inline constexpr std::array<std::string_view, 2> kWholeByDefault{"foo_vis_projectm", "foo_vis_milk2"};

[[nodiscard]] constexpr bool whole_by_default(std::string_view component) noexcept {
  return std::ranges::find(kWholeByDefault, component) != kWholeByDefault.end();
}

// The pixels (thousands) a size is drawn within; 0: whole.
[[nodiscard]] constexpr std::uint32_t budget_kilopixels(VisualizerSize size) noexcept {
  switch (size) {
    case VisualizerSize::Within1440p:
      return k1440pKilopixels;
    case VisualizerSize::Within1080p:
      return k1080pKilopixels;
    case VisualizerSize::Within720p:
      return k720pKilopixels;
    case VisualizerSize::Whole:
    case VisualizerSize::Auto:
      break;
  }
  return 0;
}

// A kept value as a speed or a size; out of range (an older or newer kind of value): none.
[[nodiscard]] constexpr bool valid_speed(std::int64_t kept) noexcept {
  return kept >= 0 && std::cmp_less(kept, kVisualizerSpeeds);
}
[[nodiscard]] constexpr bool valid_size(std::int64_t kept) noexcept {
  return kept >= 0 && std::cmp_less(kept, kVisualizerSizes);
}

}  // namespace foc::video
