// How large a hosted visualizer draws against the place it fills in the cast picture.
//
// A visualizer that draws on the graphics card spends its time per pixel: projectM at
// 2160p draws its place in the layout - 3600 x 1280, 4.6 million pixels - 7 times a second
// on this PC's Intel graphics, and 61 times at 2.0 million (2026-12-06). Drawn smaller and
// scaled up into its place, it keeps up; the place stays the same.
//
// The user's shape (2026-12-06): "contract the visualizer canvas relative to desired
// canvas size when struggling ... its minimum be a factor of the original size, same
// aspect ratio". Sizes are eighths of the place each way, at least half (a quarter of the
// pixels). Smaller at once when it has fallen behind for a few seconds - straight to the
// size its speed says it needs; larger one step at a time after a calm, and back at once
// if it falls behind there, the next calm twice as long (each resize starts the
// visualizer's drawing again: rare). A shrink that did not make it faster - a visualizer
// that draws at its own pace, or waits on the processor - is undone, and not tried again.
//
// Pure: the pipeline tells it each second's pictures; it says what to draw at.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace foc::video {

class DrawScale {
 public:
  static constexpr std::uint32_t kWhole = 8;  // eighths of the place, each way
  static constexpr std::uint32_t kLeast = 4;  // half each way
  static constexpr double kEnough = 0.85;
  static constexpr std::uint32_t kCalmSeconds = 30;
  static constexpr std::uint32_t kMostCalmSeconds = 8 * 60;
  static constexpr double kHelped = 1.2;

  struct Settings {
    std::uint32_t behind_seconds = 3;  // judged seconds in a row under `enough`
    double enough = kEnough;           // of the pictures wanted
    std::uint32_t settle_seconds = 2;  // after a resize: not judged (the visualizer starts over)
    std::uint32_t calm_seconds = kCalmSeconds;  // keeping up, before one step larger
    std::uint32_t most_calm_seconds = kMostCalmSeconds;
    // A shrink that brought less than this much more of the pictures wanted did not help.
    double helped = kHelped;
  };

  enum class Why : std::uint8_t {
    Behind,    // fell behind: smaller
    Calm,      // kept up: a step larger
    BackDown,  // fell behind at the larger size just tried: back, and a longer calm
    NoHelp     // smaller did not make it faster: whole again, and left there
  };
  struct Change {
    std::uint32_t eighths = kWhole;
    Why why = Why::Behind;
    double ratio = 0.0;  // of the pictures wanted it drew (the seconds that decided)
  };

  DrawScale() : DrawScale(Settings{}) {}
  explicit DrawScale(const Settings& settings) noexcept : settings_(settings), calm_needed_(settings.calm_seconds) {}

  [[nodiscard]] std::uint32_t eighths() const noexcept { return eighths_; }
  // Whether it stopped trying (a shrink did not help).
  [[nodiscard]] bool given_up() const noexcept { return given_up_; }

  // Once a second: the pictures the visualizer drew, of those wanted. `judged` false when
  // the second says nothing of its speed (idle, catching up, no stream, just started).
  // A change: draw at that size from now.
  [[nodiscard]] std::optional<Change> second(std::uint32_t drawn, std::uint32_t wanted, bool judged) noexcept {
    if (!judged || wanted == 0) {
      return std::nullopt;
    }
    if (settle_ > 0) {
      --settle_;
      return std::nullopt;
    }
    const double ratio = static_cast<double>(drawn) / static_cast<double>(wanted);
    if (checking_) {
      return check(ratio);
    }
    if (ratio < settings_.enough) {
      calm_ = 0;
      behind_sum_ += ratio;
      if (++behind_ < settings_.behind_seconds) {
        return std::nullopt;
      }
      const double average = behind_sum_ / behind_;
      behind_ = 0;
      behind_sum_ = 0.0;
      if (tried_larger_) {  // the step just tried was too large
        tried_larger_ = false;
        calm_needed_ = std::min(calm_needed_ * 2, settings_.most_calm_seconds);
        return resize(eighths_ - 1, Why::BackDown, average);
      }
      if (eighths_ <= kLeast || given_up_) {
        return std::nullopt;
      }
      checking_ = true;
      shrunk_from_ratio_ = average;
      return resize(fitting(average), Why::Behind, average);
    }
    behind_ = 0;
    behind_sum_ = 0.0;
    if (++calm_ < calm_needed_) {
      return std::nullopt;
    }
    calm_ = 0;
    if (tried_larger_) {  // kept up a whole calm at the size tried: it stays
      tried_larger_ = false;
    }
    if (eighths_ >= kWhole) {
      return std::nullopt;
    }
    tried_larger_ = true;
    return resize(eighths_ + 1, Why::Calm, ratio);
  }

 private:
  // The size its speed says it needs: the pixels drawn a second are what it can do, so
  // the area shrinks by the share it drew - the largest step that fits, at least a step
  // down, never below kLeast (still behind there: on down after the next few seconds).
  [[nodiscard]] std::uint32_t fitting(double ratio) const noexcept {
    const double side = std::sqrt(std::max(ratio, 0.0));
    const auto eighths = static_cast<std::uint32_t>(std::floor(side * static_cast<double>(eighths_)));
    return std::clamp(eighths, kLeast, eighths_ - 1);
  }

  // The seconds after a shrink: faster, or it did not help.
  [[nodiscard]] std::optional<Change> check(double ratio) noexcept {
    check_sum_ += ratio;
    if (++checked_ < settings_.behind_seconds) {
      return std::nullopt;
    }
    const double average = check_sum_ / checked_;
    checking_ = false;
    checked_ = 0;
    check_sum_ = 0.0;
    if (average < shrunk_from_ratio_ * settings_.helped && average < settings_.enough) {
      given_up_ = true;
      return resize(kWhole, Why::NoHelp, average);
    }
    return std::nullopt;  // (faster: from here as any other second)
  }

  [[nodiscard]] std::optional<Change> resize(std::uint32_t eighths, Why why, double ratio) noexcept {
    eighths_ = eighths;
    settle_ = settings_.settle_seconds;
    calm_ = 0;
    return Change{.eighths = eighths, .why = why, .ratio = ratio};
  }

  Settings settings_;
  std::uint32_t eighths_ = kWhole;
  std::uint32_t behind_ = 0;
  double behind_sum_ = 0.0;
  std::uint32_t calm_ = 0;
  std::uint32_t calm_needed_;
  std::uint32_t settle_ = 0;
  bool tried_larger_ = false;
  bool checking_ = false;
  std::uint32_t checked_ = 0;
  double check_sum_ = 0.0;
  double shrunk_from_ratio_ = 0.0;
  bool given_up_ = false;
};

// Why, in a word or two (the Video page, the trace).
[[nodiscard]] constexpr std::string_view draw_scale_why(DrawScale::Why why) noexcept {
  switch (why) {
    case DrawScale::Why::Behind:
      return "fell behind";
    case DrawScale::Why::Calm:
      return "kept up";
    case DrawScale::Why::BackDown:
      return "fell behind larger";
    case DrawScale::Why::NoHelp:
      return "smaller did not help";
  }
  return "";
}

// A side of `place` pixels drawn at `eighths`: even (NV12's colour is per 2 x 2), at least 2.
[[nodiscard]] constexpr std::uint32_t drawn_side(std::uint32_t place, std::uint32_t eighths) noexcept {
  const std::uint32_t side = (place * eighths / DrawScale::kWhole) & ~std::uint32_t{1};
  return side < 2 ? 2 : side;
}

}  // namespace foc::video
