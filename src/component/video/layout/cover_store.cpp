#include "cover_store.h"

#include <SDK/foobar2000.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

#include "core/sync.h"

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
  while (bytes() > kMostBytes) {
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
}

void CoverStore::close() noexcept {
  const MutexLock lock(mutex_);
  closed_ = true;
  keys_.fill(Key{});
  decoded_.fill(Decoded{});
}

std::size_t CoverStore::bytes() const noexcept {
  std::size_t total = 0;
  for (const Decoded& kept : decoded_) {
    if (kept.pixels != nullptr) {
      total += kept.pixels->pixels.size();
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
