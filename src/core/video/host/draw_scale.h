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
// Pure: the pipeline tells it each second the pictures the visualizer could draw at its
// size, from its own drawing time (drawable, below), and the pictures wanted; it says what to
// draw at. (Until 2026-12-07 the pictures shown: those the encoder's stride lets through too,
// so a slow encoder made the visualizer draw smaller for nothing - measured: projectM's heavy
// preset at half size 18 new a second, whole 17-20.)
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
  // A shrink after which the pictures shown rose less than this, and still short, did not
  // help the stream (whatever it did for the drawing).
  static constexpr double kStreamHelped = 1.1;

  struct Settings {
    std::uint32_t behind_seconds = 3;           // judged seconds in a row under `enough`
    double enough = kEnough;                    // of the pictures wanted
    std::uint32_t settle_seconds = 2;           // after a resize: not judged (the visualizer starts over)
    std::uint32_t calm_seconds = kCalmSeconds;  // keeping up, before one step larger
    std::uint32_t most_calm_seconds = kMostCalmSeconds;
    // A shrink that brought less than this much more of the pictures wanted did not help.
    double helped = kHelped;
  };

  enum class Why : std::uint8_t {
    Behind,    // fell behind: smaller
    Calm,      // kept up: a step larger
    BackDown,  // fell behind at the larger size just tried: back, and a longer calm
    NoHelp,    // smaller did not make it faster: whole again, and left there
    Held       // smaller drew faster, but the stream did not follow (held after the drawing)
  };
  struct Change {
    std::uint32_t eighths = kWhole;
    Why why = Why::Behind;
    double ratio = 0.0;  // of the pictures wanted it drew (the seconds that decided)
  };

  DrawScale() : DrawScale(Settings{}) {}
  explicit DrawScale(const Settings& settings) noexcept
      : settings_(settings), calm_needed_(settings.calm_seconds) {}

  [[nodiscard]] std::uint32_t eighths() const noexcept { return eighths_; }
  // Whether it stopped trying for now (a shrink did not help, or was refused): for
  // most_calm_seconds of judged seconds, then it tries again - never for good.
  [[nodiscard]] bool given_up() const noexcept { return given_up_; }

  // The size it moved to could not be had (the visualizer gave no picture at it): back at
  // `eighths`, and no more tries for a while.
  void refused(std::uint32_t eighths) noexcept {
    eighths_ = eighths;
    give_up();
  }

  // Once a second: the pictures the visualizer drew, of those wanted. `judged` false when
  // the second says nothing of its speed (idle, catching up, no stream, just started).
  // A change: draw at that size from now.
  [[nodiscard]] std::optional<Change> second(std::uint32_t drawn, std::uint32_t wanted,
                                             bool judged) noexcept {
    return second(drawn, drawn, wanted, judged);
  }
  // The same, with the pictures the stream showed (`shown`): a shrink helped only if both rose.
  [[nodiscard]] std::optional<Change> second(std::uint32_t drawn, std::uint32_t shown, std::uint32_t wanted,
                                             bool judged) noexcept {
    if (!judged || wanted == 0) {
      return std::nullopt;
    }
    if (settle_ > 0) {
      --settle_;
      return std::nullopt;
    }
    if (given_up_ && ++given_up_for_ >= settings_.most_calm_seconds) {
      given_up_ = false;  // (a while on: another try)
    }
    const double ratio = static_cast<double>(drawn) / static_cast<double>(wanted);
    const double shown_ratio = static_cast<double>(shown) / static_cast<double>(wanted);
    if (checking_) {
      return check(ratio, shown_ratio);
    }
    if (ratio < settings_.enough) {
      calm_ = 0;
      behind_sum_ += ratio;
      shown_behind_sum_ += shown_ratio;
      if (++behind_ < settings_.behind_seconds) {
        return std::nullopt;
      }
      const double average = behind_sum_ / behind_;
      const double shown_average = shown_behind_sum_ / behind_;
      behind_ = 0;
      behind_sum_ = 0.0;
      shown_behind_sum_ = 0.0;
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
      shown_from_ratio_ = shown_average;
      return resize(fitting(average), Why::Behind, average);
    }
    behind_ = 0;
    behind_sum_ = 0.0;
    shown_behind_sum_ = 0.0;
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

  // The seconds after a shrink: faster, or it did not help - the drawing (NoHelp), or the
  // stream for all the drawing's speed (Held).
  [[nodiscard]] std::optional<Change> check(double ratio, double shown_ratio) noexcept {
    check_sum_ += ratio;
    check_shown_sum_ += shown_ratio;
    if (++checked_ < settings_.behind_seconds) {
      return std::nullopt;
    }
    const double average = check_sum_ / checked_;
    const double shown_average = check_shown_sum_ / checked_;
    checking_ = false;
    checked_ = 0;
    check_sum_ = 0.0;
    check_shown_sum_ = 0.0;
    if (average < shrunk_from_ratio_ * settings_.helped && average < settings_.enough) {
      give_up();
      return resize(kWhole, Why::NoHelp, average);
    }
    if (shown_average < shown_from_ratio_ * kStreamHelped && shown_average < settings_.enough) {
      give_up();
      return resize(kWhole, Why::Held, shown_average);
    }
    return std::nullopt;  // (faster: from here as any other second)
  }

  void give_up() noexcept {
    given_up_ = true;
    given_up_for_ = 0;
    checking_ = false;
    checked_ = 0;
    check_sum_ = 0.0;
    check_shown_sum_ = 0.0;
    tried_larger_ = false;
    behind_ = 0;
    behind_sum_ = 0.0;
    shown_behind_sum_ = 0.0;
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
  double shown_behind_sum_ = 0.0;  // the pictures shown, over the seconds behind (as behind_sum_)
  double check_shown_sum_ = 0.0;
  double shown_from_ratio_ = 0.0;  // of the pictures wanted shown, before the shrink
  bool given_up_ = false;
  std::uint32_t given_up_for_ = 0;  // judged seconds since it gave up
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
    case DrawScale::Why::Held:
      return "drew faster, but the stream did not follow";
    case DrawScale::Why::NoHelp:
      return "smaller did not help";
  }
  return "";
}

// Budgets in pixels, as the pictures of those sizes hold them (thousands): what a
// visualizer's drawing costs goes with the pixels it draws, not with the picture's size -
// the user, 2026-12-06: "normalized against a common metric like ~480p, 720p 1080p 1440p
// 2160p in terms of burden, i.e. megapixels/area?".
inline constexpr std::uint32_t k720pKilopixels = 922;    // 1280 x 720
inline constexpr std::uint32_t k1080pKilopixels = 2074;  // 1920 x 1080
inline constexpr std::uint32_t k1440pKilopixels = 3686;  // 2560 x 1440

struct DrawnSize {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  bool operator==(const DrawnSize&) const = default;
};

// The size a visualizer draws at in its place of `width` x `height` with at most `most`
// thousand pixels (0: no budget): the place itself when it fits; else the same shape,
// scaled down to the budget - never below half a side (the user: "its minimum be a factor
// of the original size, same aspect ratio"); sides even (NV12's colour is per 2 x 2).
[[nodiscard]] inline DrawnSize drawn_within(std::uint32_t width, std::uint32_t height,
                                            std::uint32_t most) noexcept {
  constexpr double kPixelsPerKilopixel = 1000.0;
  constexpr double kLeastSide = 0.5;
  const double area = static_cast<double>(width) * static_cast<double>(height);
  const double budget = static_cast<double>(most) * kPixelsPerKilopixel;
  const double side = most == 0 || budget >= area ? 1.0 : std::max(std::sqrt(budget / area), kLeastSide);
  const auto even = [](double length) {
    const std::uint32_t whole = static_cast<std::uint32_t>(length) & ~std::uint32_t{1};
    return whole < 2 ? std::uint32_t{2} : whole;
  };
  return DrawnSize{.width = even(static_cast<double>(width) * side),
                   .height = even(static_cast<double>(height) * side)};
}

// A stage's times over a second: how many, and their microseconds in all.
struct StageSum {
  std::uint32_t count = 0;
  std::uint32_t us = 0;

  constexpr void add(std::uint32_t micros) noexcept {
    ++count;
    us += micros;
  }
  [[nodiscard]] constexpr std::uint32_t mean_us() const noexcept { return count > 0 ? us / count : 0; }
};

// A second of the visualizer's drawing (on demand: the ask to its picture; live: between its
// pictures) and of the encoder's hand-overs: how many, and their microseconds in all.
struct StageSecond {
  std::uint32_t draws = 0;
  std::uint32_t draw_us = 0;
  std::uint32_t encodes = 0;
  std::uint32_t encode_us = 0;

  // Their means (0: none).
  [[nodiscard]] constexpr std::uint32_t draw_mean_us() const noexcept {
    return draws > 0 ? draw_us / draws : 0;
  }
  [[nodiscard]] constexpr std::uint32_t encode_mean_us() const noexcept {
    return encodes > 0 ? encode_us / encodes : 0;
  }
};

// What a second says about the visualizer's size (the user, 2026-12-07: "the encoder effort
// was the signal we get without even needing to toggle the canvas resolution"): the pictures
// a second it could draw at this size, from its own mean drawing time, up to those `wanted`.
// Nothing when nothing was drawn, or when it fell short with the encoder the slower of the two:
// drawing smaller would not make the stream faster (the encoder's stride and effort answer
// that).
[[nodiscard]] constexpr std::optional<std::uint32_t> drawable(const StageSecond& second,
                                                              std::uint32_t wanted) noexcept {
  if (second.draws == 0 || wanted == 0) {
    return std::nullopt;
  }
  constexpr std::uint32_t kMicrosPerSecond = 1'000'000;
  const std::uint32_t draw_mean = std::max(second.draw_mean_us(), 1U);
  const std::uint32_t can = std::min(kMicrosPerSecond / draw_mean, wanted);
  if (can < wanted && second.encode_mean_us() > draw_mean) {
    return std::nullopt;
  }
  return can;
}

// How eagerly a visualizer's size gives way (the Visualizers page's Prefer, 2026-12-07): its FPS
// kept - the size gives way at once (the defaults: three seconds under 85 %); its resolution kept
// - only when it has fallen far behind (under half the pictures wanted) for ten seconds.
[[nodiscard]] inline DrawScale::Settings draw_scale_settings(bool keep_fps) noexcept {
  if (keep_fps) {
    return DrawScale::Settings{};
  }
  constexpr std::uint32_t kLongBehind = 10;
  constexpr double kFarBehind = 0.5;
  DrawScale::Settings settings;
  settings.behind_seconds = kLongBehind;
  settings.enough = kFarBehind;
  return settings;
}

// A side of `place` pixels drawn at `eighths`: even (NV12's colour is per 2 x 2), at least 2.
[[nodiscard]] constexpr std::uint32_t drawn_side(std::uint32_t place, std::uint32_t eighths) noexcept {
  const std::uint32_t side = (place * eighths / DrawScale::kWhole) & ~std::uint32_t{1};
  return side < 2 ? 2 : side;
}

}  // namespace foc::video
