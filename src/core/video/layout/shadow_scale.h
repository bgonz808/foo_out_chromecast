// How coarse layout C's case shadows are drawn: one pixel of their buffer to 1, 2 or 4 of the
// picture's each way. Soft as they are, a coarser buffer looks the same and costs the card a quarter
// or a sixteenth of the pixels: a buffer pixel a quarter of a shadow's edge's fade or less is not seen
// (2026-12-18, the preview at 1918 x 1072 photographed, the shadows cast onto the wall: 2 each way
// within 2 levels of 1, 4 within 4 on one pixel; before them, at 2160p the shadows' pass 0.59 ms at 1,
// 0.23 at 2, 0.14 at 4). That finest is where it starts (finest_for).
//
// The card's time over the band is timed (band_clock.h), a few pictures in many. Judged a window of
// those at a time (the median: the card is shared, a spike says little): over the band's share of
// the frame, the shadows a step coarser; under it, after a calm, a step finer if the shadows' cost
// there (four times the pixels) would still leave room. A finer step that brings it over again
// goes back, and the next calm before a try is twice as long - up to a most, so a try always comes
// again (nothing is held for good).
//
// Pure: the band tells it each timed band; it says what to draw at.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace foc::video::layout {

class ShadowScale {
 public:
  static constexpr std::uint32_t kFinest = 1;
  static constexpr std::uint32_t kCoarsest = 4;
  static constexpr std::size_t kWindow = 8;         // timed bands judged together
  static constexpr std::uint32_t kCalmWindows = 4;  // under the share, before a step finer
  static constexpr std::uint32_t kMostCalmWindows = 64;
  static constexpr std::uint32_t kRoomPercent = 75;  // finer only if its estimate is under this of the share
  static constexpr std::uint32_t kFinerPixels = 4;   // a step finer: this many times the shadows' pixels

  enum class Why : std::uint8_t {
    Over,      // the band took more than its share: coarser
    Room,      // calm, with room for the finer shadows: finer
    BackDown,  // the finer step just tried took it over: back, and a longer calm
  };
  struct Change {
    std::uint32_t scale = kFinest;
    Why why = Why::Over;
    std::uint32_t band_us = 0;     // the window's median band
    std::uint32_t shadows_us = 0;  // and its shadows
  };

  ShadowScale() = default;
  // From `finest` (1, 2 or 4: finest_for), and never finer.
  [[nodiscard]] static ShadowScale from(std::uint32_t finest) noexcept {
    ShadowScale made;
    made.finest_ = std::clamp(finest, kFinest, kCoarsest);
    made.scale_ = made.finest_;
    return made;
  }
  // Fixed at `scale` (1, 2 or 4): never changed.
  [[nodiscard]] static ShadowScale fixed_at(std::uint32_t scale) noexcept {
    ShadowScale made = from(scale);
    made.fixed_ = true;
    return made;
  }
  // The finest worth drawing for shadows whose edges fade over `fade` pixels: a buffer pixel at most a
  // quarter of that (the cases' shadows with three buffer pixels across a fade differed from those
  // drawn at every pixel by 2 levels at most, on a few pixels: 2026-12-18).
  [[nodiscard]] static std::uint32_t finest_for(float fade) noexcept {
    constexpr float kPixelsAFade = 4.0F;
    std::uint32_t scale = kFinest;
    while (scale < kCoarsest && static_cast<float>(scale * 2) * kPixelsAFade <= fade) {
      scale *= 2;
    }
    return scale;
  }

  [[nodiscard]] std::uint32_t scale() const noexcept { return scale_; }
  [[nodiscard]] std::uint32_t finest() const noexcept { return finest_; }
  [[nodiscard]] bool fixed() const noexcept { return fixed_; }

  // A timed band: the card's time over all of it and over its shadows, and the band's share of the
  // frame (all microseconds). A change: draw the shadows at that scale from now.
  [[nodiscard]] std::optional<Change> sample(std::uint32_t band_us, std::uint32_t shadows_us,
                                             std::uint32_t share_us) noexcept {
    if (fixed_ || share_us == 0) {
      return std::nullopt;
    }
    bands_.at(count_) = band_us;
    shadows_.at(count_) = shadows_us;
    if (++count_ < kWindow) {
      return std::nullopt;
    }
    count_ = 0;
    const std::uint32_t band = median(bands_);
    const std::uint32_t shadows = median(shadows_);
    if (band > share_us) {
      calm_ = 0;
      if (tried_finer_) {
        tried_finer_ = false;
        calm_needed_ = std::min(calm_needed_ * 2, kMostCalmWindows);
        return step(scale_ * 2, Why::BackDown, band, shadows);
      }
      if (scale_ >= kCoarsest) {
        return std::nullopt;  // (as coarse as they go: the rest is not the shadows')
      }
      return step(scale_ * 2, Why::Over, band, shadows);
    }
    if (++calm_ < calm_needed_) {
      return std::nullopt;
    }
    calm_ = 0;
    tried_finer_ = false;  // (a whole calm under the share at the step tried: it stays)
    if (scale_ <= finest_) {
      return std::nullopt;
    }
    const std::uint64_t finer =
        static_cast<std::uint64_t>(band) - shadows + (std::uint64_t{shadows} * kFinerPixels);
    if (finer * 100 > std::uint64_t{share_us} * kRoomPercent) {
      return std::nullopt;
    }
    tried_finer_ = true;
    return step(scale_ / 2, Why::Room, band, shadows);
  }

 private:
  [[nodiscard]] static std::uint32_t median(std::array<std::uint32_t, kWindow> values) noexcept {
    std::ranges::nth_element(values, values.begin() + (kWindow / 2));
    return values.at(kWindow / 2);
  }
  [[nodiscard]] std::optional<Change> step(std::uint32_t scale, Why why, std::uint32_t band,
                                           std::uint32_t shadows) noexcept {
    scale_ = std::clamp(scale, finest_, kCoarsest);
    return Change{.scale = scale_, .why = why, .band_us = band, .shadows_us = shadows};
  }

  std::array<std::uint32_t, kWindow> bands_{};
  std::array<std::uint32_t, kWindow> shadows_{};
  std::size_t count_ = 0;
  std::uint32_t scale_ = kFinest;
  std::uint32_t finest_ = kFinest;
  std::uint32_t calm_ = 0;
  std::uint32_t calm_needed_ = kCalmWindows;
  bool tried_finer_ = false;
  bool fixed_ = false;
};

}  // namespace foc::video::layout
