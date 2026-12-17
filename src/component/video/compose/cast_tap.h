// The cast's own visualizer pictures, shrunk, for the preview drawing as the cast will: one
// instance - while a cast runs, the preview shows the TV's pictures instead of its own
// copy's (the user, 2026-12-05: "the instance on the TV is not the instance in my
// preview"; "a now cheap"). The TV's pictures are made ahead of what it plays (by the
// sound it holds), so they come with how far ahead they are.
//
// The preview says what it wants each time it looks (want()); the cast's picture thread,
// while that is wanted lately, shrinks its visualizer's picture on the card and puts it
// here a few dozen times a second (put()); the preview takes the newest (latest()). Only
// bytes cross: nothing on a graphics card is shared between the two.
#pragma once

#include <guiddef.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "core/attributes.h"
#include "core/sync.h"

namespace foc {

struct HostedFrame;

class CastTap {
 public:
  static CastTap& instance();

  struct Wanted {
    GUID visualizer{};
    std::uint32_t width = 0;  // the preview's place for it, in pixels
    std::uint32_t height = 0;
  };
  // The preview, each time it looks; and when it goes (or stops drawing as the cast will).
  void want(const Wanted& wanted) FOC_EXCLUDES(mutex_);
  void unwant() FOC_EXCLUDES(mutex_);
  // The cast's picture thread: the size its visualizer's pictures are wanted at, if a
  // preview of that visualizer asked lately.
  [[nodiscard]] std::optional<Wanted> wanted(const GUID& visualizer) const FOC_EXCLUDES(mutex_);
  // The cast's picture thread: a shrunk picture (blue first, top row first), and how far
  // ahead of what the device plays it is.
  void put(std::span<const std::uint32_t> pixels, std::uint32_t width, std::uint32_t height,
           double ahead_seconds) FOC_EXCLUDES(mutex_);

  // The preview: the newest picture, if newer than number `after`; and how far ahead it is.
  [[nodiscard]] bool latest(std::uint64_t after, HostedFrame& out, double& ahead_seconds) const
      FOC_EXCLUDES(mutex_);
  // Pictures come (one came lately): the preview shows them, not its own copy's.
  [[nodiscard]] bool live() const FOC_EXCLUDES(mutex_);

 private:
  CastTap() = default;
  static void write_sample(std::span<const std::uint32_t> pixels, std::uint32_t width, std::uint32_t height);

  using Clock = std::chrono::steady_clock;
  mutable Mutex mutex_;
  std::optional<Wanted> wanted_ FOC_GUARDED_BY(mutex_);
  Clock::time_point wanted_at_ FOC_GUARDED_BY(mutex_);
  std::vector<std::uint32_t> pixels_ FOC_GUARDED_BY(mutex_);
  std::uint32_t width_ FOC_GUARDED_BY(mutex_) = 0;
  std::uint32_t height_ FOC_GUARDED_BY(mutex_) = 0;
  std::uint64_t number_ FOC_GUARDED_BY(mutex_) = 0;
  double ahead_ FOC_GUARDED_BY(mutex_) = 0.0;
  Clock::time_point put_at_ FOC_GUARDED_BY(mutex_);
  Clock::time_point first_put_at_ FOC_GUARDED_BY(mutex_);  // (the test sample)
  bool sampled_ FOC_GUARDED_BY(mutex_) = false;
};

}  // namespace foc
