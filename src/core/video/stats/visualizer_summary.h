// What a visualizer's last cast came to, kept per visualizer (the Visualizers page shows it in
// its row when that visualizer is not the one being cast): the size it was drawn at, the frame
// rate it was asked for, how many new pictures it gave in how many seconds and in how many of
// those it fell short, the route its pictures came by, and the marks (min, median, p90, p95,
// p99, max - the stage timings' digest) of three timings per frame: its own drawing, the
// encoder's time, and the whole frame. And, for frames on demand, how its asks ended (its own pace,
// or no answer: core/video/host/answer_watch.h), and why its pictures were read back where they were
// (another card, or no sharing). Written once when a stream ends - never a second at a time - as one
// line of text.
#pragma once

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "core/video/host/answer_watch.h"

namespace foc::video {

struct VisualizerSummary {
  static constexpr std::size_t kMarks = 6;          // min, median, p90, p95, p99, max
  using Marks = std::array<std::uint32_t, kMarks>;  // microseconds

  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t target_fps = 0;    // new pictures a second it was asked for
  std::uint32_t seconds = 0;       // seconds it was cast (streaming, not idle)
  std::uint32_t late_seconds = 0;  // of those, the seconds under kLateShare of the target
  std::uint32_t route = 0;         // how its pictures came (PictureRoute, as a number)
  // Why its pictures were read back instead of shared on the card (the copy's ShareRefused: 1 another
  // card, 2 no sharing; 0 neither), and the card it drew on (its PCI vendor; 0 not known).
  std::uint32_t refused = 0;
  std::uint32_t drawn_vendor = 0;
  std::uint64_t new_pictures = 0;
  Answers answers{};  // frames on demand: its asks, by how they ended
  Marks draw{};
  Marks encoder{};
  Marks frame{};

  // A second is late when its new pictures fall under this many tenths of the target.
  static constexpr std::uint32_t kLateTenths = 9;
  // Late habitually: at least a fifth of its seconds, over at least this many seconds.
  static constexpr std::uint32_t kLateFifths = 1;
  static constexpr std::uint32_t kLeastSeconds = 30;

  [[nodiscard]] static constexpr bool late_second(std::uint32_t new_pictures, std::uint32_t target) noexcept {
    constexpr std::uint32_t kTenths = 10;
    return new_pictures * kTenths < target * kLateTenths;
  }
  [[nodiscard]] double achieved_fps() const noexcept {
    return seconds == 0 ? 0.0 : static_cast<double>(new_pictures) / static_cast<double>(seconds);
  }
  // Its asks, in whole percent: declined (its own pace), and none in time (no answer).
  [[nodiscard]] std::uint64_t declined_percent() const noexcept {
    return answers.asked == 0 ? 0 : (answers.declined * kWhole) / answers.asked;
  }
  [[nodiscard]] std::uint64_t unanswered_percent() const noexcept {
    return answers.asked == 0 ? 0 : (answers.unanswered * kWhole) / answers.asked;
  }
  [[nodiscard]] bool own_pace() const noexcept { return declined_percent() >= AnswerWatch::kOwnPacePercent; }
  [[nodiscard]] bool no_answer() const noexcept {
    return unanswered_percent() >= AnswerWatch::kNoAnswerPercent;
  }
  [[nodiscard]] bool habitually_late() const noexcept {
    constexpr std::uint32_t kFifths = 5;
    return seconds >= kLeastSeconds && late_seconds * kFifths >= seconds * kLateFifths;
  }
  bool operator==(const VisualizerSummary&) const = default;

 private:
  static constexpr std::uint64_t kWhole = 100;
};

// One line: the numbers, separated by spaces (kept in foobar2000's configuration).
[[nodiscard]] inline std::string summary_text(const VisualizerSummary& summary) {
  std::string text = std::format("2 {} {} {} {} {} {} {} {} {} {} {} {}", summary.width, summary.height,
                                 summary.target_fps, summary.seconds, summary.late_seconds, summary.route,
                                 summary.refused, summary.drawn_vendor, summary.new_pictures,
                                 summary.answers.asked, summary.answers.declined, summary.answers.unanswered);
  for (const VisualizerSummary::Marks* marks : {&summary.draw, &summary.encoder, &summary.frame}) {
    for (const std::uint32_t mark : *marks) {
      text += std::format(" {}", mark);
    }
  }
  return text;
}

// The line read back; none if it is not one (a later version's, damaged). Version 1 (until 0.0.112) had
// no asks and no reasons: read as none.
[[nodiscard]] inline std::optional<VisualizerSummary> summary_from(std::string_view text) {
  std::size_t at = 0;
  const auto next = [&text, &at](auto& value) {
    while (at < text.size() && text[at] == ' ') {
      ++at;
    }
    const std::string_view rest = text.substr(at);
    const auto [end, error] =
        std::from_chars(std::to_address(rest.begin()), std::to_address(rest.end()), value);
    if (error != std::errc()) {
      return false;
    }
    at += static_cast<std::size_t>(end - std::to_address(rest.begin()));
    return true;
  };
  std::uint32_t version = 0;
  VisualizerSummary summary;
  if (!next(version) || (version != 1 && version != 2) || !next(summary.width) || !next(summary.height) ||
      !next(summary.target_fps) || !next(summary.seconds) || !next(summary.late_seconds) ||
      !next(summary.route)) {
    return std::nullopt;
  }
  if (version == 2 && (!next(summary.refused) || !next(summary.drawn_vendor))) {
    return std::nullopt;
  }
  if (!next(summary.new_pictures)) {
    return std::nullopt;
  }
  if (version == 2 && (!next(summary.answers.asked) || !next(summary.answers.declined) ||
                       !next(summary.answers.unanswered))) {
    return std::nullopt;
  }
  for (VisualizerSummary::Marks* marks : {&summary.draw, &summary.encoder, &summary.frame}) {
    for (std::uint32_t& mark : *marks) {
      if (!next(mark)) {
        return std::nullopt;
      }
    }
  }
  return summary;
}

}  // namespace foc::video
