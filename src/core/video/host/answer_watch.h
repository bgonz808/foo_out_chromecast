// How a visualizer answers the frames asked of it (frames on demand), and what is wrong when it gives
// fewer pictures than asked (the user, 2026-12-21: "being able to delineate error/smoothness trouble is
// needed"). Two kinds, told apart by how each ask ended:
// - its own pace: it read its clock at the next frame's time and would not draw then - a schedule of its
//   own, slower than the frames, set in its own settings (the Spectrum Analyzer's refresh rate limit at
//   30 under a 60 cast: every other ask). The frames between repeat at once; its setting is the fix.
// - no answer: no picture within the patience, and it did not decline - it does not draw when asked: a
//   gap in how it is hosted (or a drawing slower than the patience), not a setting of its own.
// Judged over its last kWindowSeconds of asks: told once as a kind begins, and again only after it has
// been gone for kClearSeconds. It changes nothing; it only tells.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace foc::video {

// Asks, by how each ended.
struct Answers {
  std::uint64_t asked = 0;
  std::uint64_t declined = 0;    // it would not draw for that time: its own pace
  std::uint64_t unanswered = 0;  // no picture in time, and not declined

  Answers& operator+=(const Answers& other) noexcept {
    asked += other.asked;
    declined += other.declined;
    unanswered += other.unanswered;
    return *this;
  }
  Answers& operator-=(const Answers& other) noexcept {
    asked -= other.asked;
    declined -= other.declined;
    unanswered -= other.unanswered;
    return *this;
  }
  bool operator==(const Answers&) const = default;
};

class AnswerWatch {
 public:
  enum class Trouble : std::uint8_t { OwnPace, NoAnswer };
  static constexpr std::uint32_t kWindowSeconds = 10;
  static constexpr std::uint32_t kClearSeconds = 30;
  // The shares of the window's asks (percent) that make each kind. A visualizer at half the cast's
  // rate declines every other ask, at its rate next to none; a cast without trouble leaves 0.3 % of
  // its asks without a picture (the Spectrum Analyzer at 2160p60 on the mock TV, 2026-12-21: 25 of
  // 7238).
  static constexpr std::uint64_t kOwnPacePercent = 20;
  static constexpr std::uint64_t kNoAnswerPercent = 5;

  struct Told {
    Trouble trouble = Trouble::OwnPace;
    Answers over;  // the window's asks
  };

  // Once a second that asked for frames: that second's asks. A kind to tell, if one begins now
  // (one a second: another beginning with it is told the next).
  std::optional<Told> second(const Answers& answers) noexcept {
    over_ -= window_.at(at_);
    window_.at(at_) = answers;
    over_ += answers;
    at_ = (at_ + 1) % kWindowSeconds;
    filled_ = filled_ < kWindowSeconds ? filled_ + 1 : filled_;
    std::optional<Told> told;
    for (const Trouble trouble : {Trouble::OwnPace, Trouble::NoAnswer}) {
      Kind& kind = kinds_.at(static_cast<std::size_t>(trouble));
      if (!showing(trouble)) {
        kind.clear = kind.on ? kind.clear + 1 : 0;
        if (kind.on && kind.clear >= kClearSeconds) {
          kind.on = false;  // gone a while: told again should it come back
        }
        continue;
      }
      kind.clear = 0;
      if (!kind.on && !told) {
        kind.on = true;
        told = Told{.trouble = trouble, .over = over_};
      }
    }
    return told;
  }

  // The window's asks so far.
  [[nodiscard]] Answers over() const noexcept { return over_; }

 private:
  struct Kind {
    bool on = false;
    std::uint32_t clear = 0;  // seconds in a row without it, while on
  };

  [[nodiscard]] bool showing(Trouble trouble) const noexcept {
    constexpr std::uint64_t kWhole = 100;
    if (filled_ < kWindowSeconds || over_.asked == 0) {
      return false;
    }
    return trouble == Trouble::OwnPace ? over_.declined * kWhole >= over_.asked * kOwnPacePercent
                                       : over_.unanswered * kWhole >= over_.asked * kNoAnswerPercent;
  }

  std::array<Answers, kWindowSeconds> window_{};
  Answers over_;
  std::uint32_t at_ = 0;
  std::uint32_t filled_ = 0;
  std::array<Kind, 2> kinds_{};
};

}  // namespace foc::video
