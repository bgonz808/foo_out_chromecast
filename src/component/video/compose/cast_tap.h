// The cast's own pictures, shrunk, for the preview drawing as the cast will: one instance -
// while a cast runs, the preview shows the TV's pictures instead of its own copy's (the user,
// 2026-12-05: "the instance on the TV is not the instance in my preview"; "a now cheap"). The
// TV's pictures are made ahead of what it plays (by the sound it holds), so they come with how
// far ahead they are.
//
// The preview says what it wants each time it looks (want()); the cast's picture thread, while
// that is wanted lately, shrinks its picture on the card and puts it here a few dozen times a
// second; the preview takes the newest. Two ways:
// - whole (put_whole, latest_whole): the preview's device is on the cast's card - the whole
//   picture, left on the card (core/video/gpu/shared_pictures.h, its textures made on the
//   preview's device). The preview composes nothing meanwhile: measured 2026-12-19 (sandbox,
//   1080p cast, Spectrum Analyzer), the preview composing its own cost 20 ms a second on its
//   thread, 5 more on the cast's for the bytes, 160 MB of memory and 114 MB on the card;
// - the visualizer's place (put, latest): otherwise - bytes, composed into the preview's own
//   picture.
//
// Which the preview shows - the cast's pictures or its own - follows the cast's stream: from its
// first picture until it ends (cast_ended), not the pictures' gaps. A cast's pictures come in
// bursts while it runs ahead of the TV; deciding by "one came in the last half second" flipped
// the preview between the two (its own sharp, the cast's shrunk) - the flicker between two
// sharpnesses the user saw, 2026-12-19. Between streams (a skip, a seek: the next comes within
// milliseconds) the cast's last picture stays; no stream for a second, or no picture for
// kStaleFor, and the cast counts as ended.
#pragma once

#include <SDK/foobar2000.h>

#include <d3d11.h>
#include <guiddef.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "core/attributes.h"
#include "core/sync.h"
#include "core/video/gpu/shared_pictures.h"

namespace foc {

struct HostedFrame;

class CastTap {
 public:
  static CastTap& instance();

  struct Wanted {
    GUID visualizer{};
    std::uint32_t width = 0;  // the preview's place for it, in pixels
    std::uint32_t height = 0;
    std::uint32_t picture_width = 0;  // the preview's whole picture, in pixels
    std::uint32_t picture_height = 0;
    // The preview's device: the whole picture is handed over on it, if it is on the cast's card.
    Microsoft::WRL::ComPtr<ID3D11Device> reader;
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

  // The cast's picture thread: the whole picture, on the card (Wanted::reader's).
  void put_whole(const video::SharedPicture& picture, double ahead_seconds) FOC_EXCLUDES(mutex_);
  // The cast's picture thread: its stream ended, and the next has not begun (a skip, a seek, a
  // stop); and its thread ended: the preview makes its own.
  void cast_between() FOC_EXCLUDES(mutex_);
  void cast_ended() FOC_EXCLUDES(mutex_);

  // The preview: the newest picture, if newer than number `after`; and how far ahead it is.
  [[nodiscard]] bool latest(std::uint64_t after, HostedFrame& out, double& ahead_seconds) const
      FOC_EXCLUDES(mutex_);
  // The preview: the newest whole picture, if newer than number `after`: its number (0: none).
  [[nodiscard]] std::uint64_t latest_whole(std::uint64_t after, video::SharedPicture& out,
                                           double& ahead_seconds) const FOC_EXCLUDES(mutex_);
  // A cast's pictures come (its stream runs), and which: the preview shows them, not its own.
  enum class Live : std::uint8_t { None, Place, Whole };
  [[nodiscard]] Live live() const FOC_EXCLUDES(mutex_);

 private:
  CastTap() = default;
  static void write_sample(std::span<const std::uint32_t> pixels, std::uint32_t width, std::uint32_t height);

  using Clock = std::chrono::steady_clock;
  mutable Mutex mutex_;
  std::optional<Wanted> wanted_ FOC_GUARDED_BY(mutex_);
  Clock::time_point wanted_at_ FOC_GUARDED_BY(mutex_);
  std::vector<std::uint32_t> pixels_ FOC_GUARDED_BY(mutex_);
  std::optional<video::SharedPicture> whole_ FOC_GUARDED_BY(mutex_);  // the latest, if it was whole
  std::uint32_t width_ FOC_GUARDED_BY(mutex_) = 0;
  std::uint32_t height_ FOC_GUARDED_BY(mutex_) = 0;
  std::uint64_t number_ FOC_GUARDED_BY(mutex_) = 0;
  double ahead_ FOC_GUARDED_BY(mutex_) = 0.0;
  Clock::time_point put_at_ FOC_GUARDED_BY(mutex_);
  Clock::time_point first_put_at_ FOC_GUARDED_BY(mutex_);  // (the test sample)
  bool sampled_ FOC_GUARDED_BY(mutex_) = false;
  bool running_ FOC_GUARDED_BY(mutex_) = false;  // a picture came since the cast's stream began
  std::optional<Clock::time_point> between_ FOC_GUARDED_BY(mutex_);  // since when no stream (cast_between)
};

}  // namespace foc
