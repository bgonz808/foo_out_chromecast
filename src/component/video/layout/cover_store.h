// Covers kept for the whole process (the user, 2026-12-08: after a visualizer was changed, the covers
// beside the current one took a while to come back - each new picture read every cover's file and
// decoded every cover again). Kept here instead, for whichever picture asks next - the cast's, the
// preview's, one made again for another visualizer or layout: which cover a track has (its bytes'
// hash, from its file read once; 0: it has none), covers decoded at a size, and their files' bytes (a
// new size is decoded from them: the user's library may be on another computer - 2026-12-23, a Layout
// change read every cover of the band again over the network, and showed them a minute later).
// Bounded - fixed places, the least lately used replaced, a ceiling on the bytes - and let go once
// unused for a while, and at quit: nothing held forever. A cover a picture still shows is used:
// the band's worker says so as it looks (touch).
#pragma once

#include <SDK/foobar2000.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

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
  // The cover `key` decoded at another size, if kept (core/video/layout/kept_side.h): one that serves a
  // place `side` pixels a side as it is, else the nearest - to show while that size is decoded. Layout
  // C's look of it (`ground`) is asked for, or not: one made with it serves either way.
  struct Near {
    std::shared_ptr<const CoverPixels> pixels;  // none kept: null
    UINT side = 0;                              // the size it was decoded at
    bool serves = false;
  };
  [[nodiscard]] Near nearest(std::uint64_t key, UINT side, bool ground) FOC_EXCLUDES(mutex_);
  // The cover `key`'s file bytes, if kept (null: read the file).
  [[nodiscard]] album_art_data_ptr bytes(std::uint64_t key) FOC_EXCLUDES(mutex_);
  void keep_bytes(std::uint64_t key, const album_art_data_ptr& bytes) FOC_EXCLUDES(mutex_);
  // The covers `keys` are still shown: their tracks' keys, pixels and bytes count as used now.
  void touch(std::span<const std::uint64_t> keys) noexcept FOC_EXCLUDES(mutex_);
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
  // The files' bytes of as many covers, and at most this much of them (a cover is a few hundred
  // kilobytes as a rule; one past the ceiling alone is not kept).
  static constexpr std::size_t kFiles = kDecoded;
  static constexpr std::size_t kMostFileBytes = std::size_t{24} << 20U;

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

  struct File {
    album_art_data_ptr bytes;
    Clock::time_point used;
    std::uint64_t key = 0;
  };

  CoverStore() = default;
  [[nodiscard]] std::size_t pixel_bytes() const noexcept FOC_REQUIRES(mutex_);
  [[nodiscard]] std::size_t file_bytes() const noexcept FOC_REQUIRES(mutex_);

  mutable Mutex mutex_;
  std::array<Key, kKeys> keys_ FOC_GUARDED_BY(mutex_);
  std::array<Decoded, kDecoded> decoded_ FOC_GUARDED_BY(mutex_);
  std::array<File, kFiles> files_ FOC_GUARDED_BY(mutex_);
  bool closed_ FOC_GUARDED_BY(mutex_) = false;
};

}  // namespace foc::layout
