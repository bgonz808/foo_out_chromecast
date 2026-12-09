// Covers kept for the whole process (the user, 2026-12-08: after a visualizer was changed, the covers
// beside the current one took a while to come back - each new picture read every cover's file and
// decoded every cover again). Kept here instead, for whichever picture asks next - the cast's, the
// preview's, one made again for another visualizer or layout: which cover a track has (its bytes'
// hash, from its file read once; 0: it has none), and covers decoded at a size. Bounded - fixed
// places, the least lately used replaced, a ceiling on the decoded pixels' bytes - and let go once
// unused for a while, and at quit: nothing held forever.
#pragma once

#include <SDK/foobar2000.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

#include "component/video/compose/layout_painter.h"
#include "core/sync.h"

namespace foc::layout {

class CoverStore {
 public:
  using Clock = std::chrono::steady_clock;

  [[nodiscard]] static CoverStore& instance();

  // Which cover `track` has (0: none), if its file was read lately.
  [[nodiscard]] std::optional<std::uint64_t> key(const metadb_handle_ptr& track) FOC_EXCLUDES(mutex_);
  void keep_key(const metadb_handle_ptr& track, std::uint64_t key) FOC_EXCLUDES(mutex_);
  // The cover `key` decoded at most `side` pixels a side (with layout C's look of it: `ground`), if
  // kept.
  [[nodiscard]] std::shared_ptr<const CoverPixels> pixels(std::uint64_t key, UINT side, bool ground)
      FOC_EXCLUDES(mutex_);
  void keep_pixels(std::uint64_t key, UINT side, bool ground, std::shared_ptr<const CoverPixels> pixels)
      FOC_EXCLUDES(mutex_);
  // What has not been used for kUnused goes (the workers call this as they look: a few hundred
  // comparisons).
  void let_go_unused(Clock::time_point now) noexcept FOC_EXCLUDES(mutex_);
  // Everything goes, and nothing is kept from now on (at quit: before foobar2000's library).
  void close() noexcept FOC_EXCLUDES(mutex_);

 private:
  static constexpr std::chrono::minutes kUnused{2};
  // The tracks whose covers two pictures' bands read (a run's first track a slot, and one more a
  // side), and room to spare.
  static constexpr std::size_t kKeys = 128;
  // Two pictures' bands at their widest, and their current covers.
  static constexpr std::size_t kDecoded = 56;
  static constexpr std::size_t kMostBytes = std::size_t{32} << 20U;  // decoded pixels, at most

  struct Key {
    Clock::time_point used;
    std::uint64_t key = 0;
    metadb_handle_ptr track;
  };
  struct Decoded {
    std::shared_ptr<const CoverPixels> pixels;
    Clock::time_point used;
    std::uint64_t key = 0;
    UINT side = 0;
    bool ground = false;
  };

  CoverStore() = default;
  [[nodiscard]] std::size_t bytes() const noexcept FOC_REQUIRES(mutex_);

  mutable Mutex mutex_;
  std::array<Key, kKeys> keys_ FOC_GUARDED_BY(mutex_);
  std::array<Decoded, kDecoded> decoded_ FOC_GUARDED_BY(mutex_);
  bool closed_ FOC_GUARDED_BY(mutex_) = false;
};

}  // namespace foc::layout
