#include "cover_store.h"

#include <SDK/foobar2000.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include "core/sync.h"
#include "core/video/layout/kept_side.h"

namespace foc::layout {

CoverStore& CoverStore::instance() {
  static CoverStore store;
  return store;
}

std::optional<std::uint64_t> CoverStore::key(const metadb_handle_ptr& track) {
  if (track.is_empty()) {
    return std::nullopt;
  }
  const MutexLock lock(mutex_);
  const auto found = std::ranges::find(keys_, track, &Key::track);
  if (found == keys_.end()) {
    return std::nullopt;
  }
  found->used = Clock::now();
  return found->key;
}

void CoverStore::keep_key(const metadb_handle_ptr& track, std::uint64_t key) {
  if (track.is_empty()) {
    return;
  }
  const Clock::time_point now = Clock::now();
  const MutexLock lock(mutex_);
  if (closed_) {
    return;
  }
  // Its own place, else a free one, else the one used least lately.
  Key* place = &keys_.front();
  for (Key& kept : keys_) {
    if (kept.track == track) {
      place = &kept;
      break;
    }
    if (place->track.is_valid() && (kept.track.is_empty() || kept.used < place->used)) {
      place = &kept;
    }
  }
  place->track = track;
  place->key = key;
  place->used = now;
}

std::shared_ptr<const CoverPixels> CoverStore::pixels(std::uint64_t key, UINT side, bool ground) {
  const MutexLock lock(mutex_);
  for (Decoded& kept : decoded_) {
    if (kept.pixels != nullptr && kept.key == key && kept.side == side && kept.ground == ground) {
      kept.used = Clock::now();
      return kept.pixels;
    }
  }
  return nullptr;
}

void CoverStore::keep_pixels(std::uint64_t key, UINT side, bool ground,
                             std::shared_ptr<const CoverPixels> pixels) {
  if (key == 0 || pixels == nullptr || pixels->pixels.empty()) {
    return;
  }
  const Clock::time_point now = Clock::now();
  const MutexLock lock(mutex_);
  if (closed_) {
    return;
  }
  Decoded* place = &decoded_.front();
  for (Decoded& kept : decoded_) {
    if (kept.pixels != nullptr && kept.key == key && kept.side == side && kept.ground == ground) {
      place = &kept;
      break;
    }
    if (place->pixels != nullptr && (kept.pixels == nullptr || kept.used < place->used)) {
      place = &kept;
    }
  }
  *place = Decoded{.pixels = std::move(pixels), .used = now, .key = key, .side = side, .ground = ground};
  // Over the ceiling: the others used least lately go first.
  while (pixel_bytes() > kMostBytes) {
    Decoded* oldest = nullptr;
    for (Decoded& kept : decoded_) {
      if (kept.pixels != nullptr && &kept != place && (oldest == nullptr || kept.used < oldest->used)) {
        oldest = &kept;
      }
    }
    if (oldest == nullptr) {
      break;
    }
    *oldest = Decoded{};
  }
}

CoverStore::Near CoverStore::nearest(std::uint64_t key, UINT side, bool ground) {
  std::array<std::uint32_t, kDecoded> sides{};
  const MutexLock lock(mutex_);
  for (std::size_t at = 0; at < decoded_.size(); ++at) {
    const Decoded& kept = decoded_.at(at);
    if (kept.pixels != nullptr && kept.key == key && (kept.ground || !ground)) {
      sides.at(at) = kept.side;
    }
  }
  const std::optional<video::layout::KeptSide> found = video::layout::kept_side(sides, side);
  if (!found) {
    return {};
  }
  Decoded& kept = decoded_.at(found->index);
  kept.used = Clock::now();
  return Near{.pixels = kept.pixels, .side = kept.side, .serves = found->serves};
}

album_art_data_ptr CoverStore::bytes(std::uint64_t key) {
  const MutexLock lock(mutex_);
  const auto found = std::ranges::find(files_, key, &File::key);
  if (key == 0 || found == files_.end()) {
    return {};
  }
  found->used = Clock::now();
  return found->bytes;
}

void CoverStore::keep_bytes(std::uint64_t key, const album_art_data_ptr& bytes) {
  if (key == 0 || bytes.is_empty() || bytes->size() == 0 || bytes->size() > kMostFileBytes) {
    return;
  }
  const Clock::time_point now = Clock::now();
  const MutexLock lock(mutex_);
  if (closed_) {
    return;
  }
  // Its own place, else a free one, else the one used least lately.
  File* place = &files_.front();
  for (File& kept : files_) {
    if (kept.key == key) {
      place = &kept;
      break;
    }
    if (place->key != 0 && (kept.key == 0 || kept.used < place->used)) {
      place = &kept;
    }
  }
  *place = File{.bytes = bytes, .used = now, .key = key};
  // Over the ceiling: the others used least lately go first.
  while (file_bytes() > kMostFileBytes) {
    File* oldest = nullptr;
    for (File& kept : files_) {
      if (kept.key != 0 && &kept != place && (oldest == nullptr || kept.used < oldest->used)) {
        oldest = &kept;
      }
    }
    if (oldest == nullptr) {
      break;
    }
    *oldest = File{};
  }
}

void CoverStore::touch(std::span<const std::uint64_t> keys) noexcept {
  const Clock::time_point now = Clock::now();
  const auto shown = [keys](std::uint64_t key) {
    return key != 0 && std::ranges::find(keys, key) != keys.end();
  };
  const MutexLock lock(mutex_);
  for (Key& kept : keys_) {
    if (kept.track.is_valid() && shown(kept.key)) {
      kept.used = now;
    }
  }
  for (Decoded& kept : decoded_) {
    if (kept.pixels != nullptr && shown(kept.key)) {
      kept.used = now;
    }
  }
  for (File& kept : files_) {
    if (shown(kept.key)) {
      kept.used = now;
    }
  }
}

void CoverStore::let_go_unused(Clock::time_point now) noexcept {
  const MutexLock lock(mutex_);
  for (Key& kept : keys_) {
    if (kept.track.is_valid() && now - kept.used > kUnused) {
      kept = Key{};
    }
  }
  for (Decoded& kept : decoded_) {
    if (kept.pixels != nullptr && now - kept.used > kUnused) {
      kept = Decoded{};
    }
  }
  for (File& kept : files_) {
    if (kept.key != 0 && now - kept.used > kUnused) {
      kept = File{};
    }
  }
}

void CoverStore::close() noexcept {
  const MutexLock lock(mutex_);
  closed_ = true;
  keys_.fill(Key{});
  decoded_.fill(Decoded{});
  files_.fill(File{});
}

std::size_t CoverStore::pixel_bytes() const noexcept {
  std::size_t total = 0;
  for (const Decoded& kept : decoded_) {
    if (kept.pixels != nullptr) {
      total += kept.pixels->pixels.size();
    }
  }
  return total;
}

std::size_t CoverStore::file_bytes() const noexcept {
  std::size_t total = 0;
  for (const File& kept : files_) {
    if (kept.key != 0 && kept.bytes.is_valid()) {
      total += kept.bytes->size();
    }
  }
  return total;
}

namespace {

// At quit the tracks and pixels kept are let go, before foobar2000's library is.
class CloseAtQuit : public initquit {
 public:
  void on_init() override {}
  void on_quit() override { CoverStore::instance().close(); }
};

// The SDK's registration macro expands to code this project's lint rules would reject.
// NOLINTBEGIN
initquit_factory_t<CloseAtQuit> g_close_at_quit;
// NOLINTEND

}  // namespace

}  // namespace foc::layout
