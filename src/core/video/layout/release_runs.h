// Layout C's band shows one slot per run of the same release: the tracks of an album played in
// a row are one cover, and within a release only the text changes. A release is known by its
// cover's bytes, else by its album artist and album (the user, 2026-12-07). Pure, unit tested.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "core/video/layout/band_grid.h"

namespace foc::video::layout {

// What tells one track's release from another's. 0: not known (no cover; no album).
struct ReleaseKey {
  std::uint64_t cover = 0;
  std::uint64_t text = 0;
  friend constexpr bool operator==(const ReleaseKey&, const ReleaseKey&) = default;
};

// The same release: by the covers where both tracks have one, else by the text where it is
// known. Two tracks known by neither are not taken for one release.
[[nodiscard]] constexpr bool same_release(ReleaseKey one, ReleaseKey other) noexcept {
  if (one.cover != 0 && other.cover != 0) {
    return one.cover == other.cover;
  }
  return one.text != 0 && one.text == other.text;
}

// FNV-1a over bytes, never 0 (that means "not known"); nothing hashes to 0 as well.
[[nodiscard]] constexpr std::uint64_t release_hash(std::span<const std::byte> bytes) noexcept {
  constexpr std::uint64_t kOffset = 14695981039346656037ULL;
  constexpr std::uint64_t kPrime = 1099511628211ULL;
  if (bytes.empty()) {
    return 0;
  }
  std::uint64_t hash = kOffset;
  for (const std::byte byte : bytes) {
    hash = (hash ^ static_cast<std::uint64_t>(byte)) * kPrime;
  }
  return hash == 0 ? 1 : hash;
}

// The same over text, each character's two bytes.
[[nodiscard]] constexpr std::uint64_t release_hash(std::wstring_view text) noexcept {
  constexpr std::uint64_t kOffset = 14695981039346656037ULL;
  constexpr std::uint64_t kPrime = 1099511628211ULL;
  constexpr unsigned kByte = 8;
  constexpr std::uint64_t kLowByte = 0xFF;
  if (text.empty()) {
    return 0;
  }
  std::uint64_t hash = kOffset;
  for (const wchar_t character : text) {
    const auto code = static_cast<std::uint64_t>(character);
    hash = (hash ^ (code & kLowByte)) * kPrime;
    hash = (hash ^ ((code >> kByte) & kLowByte)) * kPrime;
  }
  return hash == 0 ? 1 : hash;
}

// The releases around one track: for each, its first track's place in the timeline - nearest
// the current first, on both sides.
struct Releases {
  std::array<std::uint32_t, kMostSlots> before{};
  std::array<std::uint32_t, kMostSlots> after{};
  std::uint32_t before_count = 0;
  std::uint32_t after_count = 0;
};

// Around the track at `current` of `timeline` (tracks in the order played - those before it
// played already, those after it to come): up to `want` releases before its own run and
// after it, one per run. A release played again later, after another, is a run of its own.
[[nodiscard]] constexpr Releases releases_around(std::span<const ReleaseKey> timeline, std::size_t current,
                                                 std::size_t want) noexcept {
  Releases found;
  if (current >= timeline.size()) {
    return found;
  }
  const std::size_t most = want < kMostSlots ? want : kMostSlots;
  // Before: back over the current track's own run, then a run at a time.
  std::size_t start = current;
  while (start > 0 && same_release(timeline[start - 1], timeline[start])) {
    --start;
  }
  while (start > 0 && found.before_count < most) {
    std::size_t first = start - 1;
    while (first > 0 && same_release(timeline[first - 1], timeline[first])) {
      --first;
    }
    found.before.at(found.before_count++) = static_cast<std::uint32_t>(first);
    start = first;
  }
  // After: past the current track's run, then the first of each run.
  std::size_t at = current;
  while (at + 1 < timeline.size() && same_release(timeline[at], timeline[at + 1])) {
    ++at;
  }
  ++at;
  while (at < timeline.size() && found.after_count < most) {
    found.after.at(found.after_count++) = static_cast<std::uint32_t>(at);
    while (at + 1 < timeline.size() && same_release(timeline[at], timeline[at + 1])) {
      ++at;
    }
    ++at;
  }
  return found;
}

}  // namespace foc::video::layout
