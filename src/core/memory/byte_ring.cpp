#include "byte_ring.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <span>
#include <utility>
#include <vector>

#include "core/diagnostics/moved_bytes.h"
#include "core/sync.h"

namespace foc {
namespace ring_detail {

// One block and the pieces in it, oldest first: a list of places used round and round,
// as the bytes are. A piece is let go without a lock (its place marked gone: the
// sending thread never waits for the encoding one); the encoding side passes over the
// places marked gone, oldest first, as it places the next piece.
class Block {
 public:
  // (Made by ByteRing::replace_block, which has its memory first.)
  // NOLINTBEGIN(*-avoid-c-arrays): raw bytes, owned
  Block(std::unique_ptr<std::byte[]> memory, std::size_t size, std::size_t places)
      : memory_(std::move(memory)), size_(size), places_(std::max<std::size_t>(places, 1)) {}
  // NOLINTEND(*-avoid-c-arrays)

  struct Placed {
    std::span<std::byte> room;
    std::size_t place = 0;
    bool ok = false;
  };

  // Room for `bytes` after the newest piece: at the end, or round at the start once
  // the end has no room (the end left unused until the pieces before it are gone).
  [[nodiscard]] Placed place(std::size_t bytes) FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    pass_gone();
    if (count_ == places_.size() || bytes > size_) {
      return {};
    }
    std::size_t at = 0;
    if (count_ > 0) {
      const std::size_t tail = places_[oldest_].at;
      if (!round()) {
        if (head_ + bytes <= size_) {
          at = head_;
        } else if (bytes <= tail) {
          at = 0;
        } else {
          return {};
        }
      } else if (head_ + bytes <= tail) {
        at = head_;
      } else {
        return {};
      }
    }
    const std::size_t index = (oldest_ + count_) % places_.size();
    Place& placed = places_[index];
    placed.at = at;
    placed.bytes = bytes;
    placed.gone.store(false, std::memory_order_relaxed);  // (seen once the piece is handed over)
    ++count_;
    head_ = at + bytes;
    return Placed{
        .room = std::span<std::byte>(memory_.get(), size_).subspan(at, bytes), .place = index, .ok = true};
  }

  // A piece is done with (its bytes read): its room, and that of any done with after it,
  // is free once the pieces before it are. Any thread; no lock.
  void let_go(std::size_t place) noexcept { places_[place].gone.store(true, std::memory_order_release); }

  // The bytes from the oldest piece still held to the end of the newest (with any end
  // left unused between them).
  [[nodiscard]] std::size_t in_flight() FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    pass_gone();
    if (count_ == 0) {
      return 0;
    }
    const std::size_t tail = places_[oldest_].at;
    return round() ? (size_ - tail) + head_ : head_ - tail;
  }

  [[nodiscard]] std::size_t size() const noexcept { return size_; }

 private:
  struct Place {
    std::size_t at = 0;     // (the encoding side's, under the lock)
    std::size_t bytes = 0;  // (the same)
    std::atomic<bool> gone{false};
  };

  // The oldest places whose pieces are gone: free for the next.
  void pass_gone() FOC_REQUIRES(mutex_) {
    while (count_ > 0 && places_[oldest_].gone.load(std::memory_order_acquire)) {
      oldest_ = (oldest_ + 1) % places_.size();
      --count_;
    }
    if (count_ == 0) {
      oldest_ = 0;
      head_ = 0;
    }
  }

  // The newest piece lies before the oldest: the pieces go round the end.
  [[nodiscard]] bool round() const FOC_REQUIRES(mutex_) {
    return places_[(oldest_ + count_ - 1) % places_.size()].at < places_[oldest_].at;
  }

  const std::unique_ptr<std::byte[]> memory_;  // NOLINT(*-avoid-c-arrays): raw bytes
  const std::size_t size_;
  mutable Mutex mutex_;
  std::vector<Place> places_;  // made once, never resized (see Place)
  std::size_t oldest_ FOC_GUARDED_BY(mutex_) = 0;
  std::size_t count_ FOC_GUARDED_BY(mutex_) = 0;
  std::size_t head_ FOC_GUARDED_BY(mutex_) = 0;  // where the next piece goes
};

}  // namespace ring_detail

RingBytes::RingBytes(std::vector<std::byte> own) noexcept : own_(std::move(own)), bytes_(own_) {}

RingBytes::RingBytes(std::shared_ptr<ring_detail::Block> block, std::size_t place,
                     std::span<const std::byte> bytes FOC_LIFETIMEBOUND) noexcept
    : block_(std::move(block)), place_(place), bytes_(bytes) {}

RingBytes::RingBytes(RingBytes&& other) noexcept
    : block_(std::move(other.block_)),
      place_(other.place_),
      own_(std::exchange(other.own_, {})),  // (a vector moved keeps its memory where it was)
      bytes_(std::exchange(other.bytes_, {})) {}

RingBytes& RingBytes::operator=(RingBytes&& other) noexcept {
  if (this != &other) {
    reset();
    block_ = std::move(other.block_);
    place_ = other.place_;
    own_ = std::exchange(other.own_, {});
    bytes_ = std::exchange(other.bytes_, {});
  }
  return *this;
}

RingBytes::~RingBytes() {
  reset();
}

void RingBytes::reset() noexcept {
  bytes_ = {};
  if (block_ != nullptr) {
    block_->let_go(place_);
    block_.reset();  // the last piece of a block made smaller or larger since: the block goes
  }
  own_ = std::vector<std::byte>();
}

ByteRing::ByteRing(Limits limits) noexcept : limits_(limits), recent_(limits.remember) {}

std::size_t ByteRing::block_for(std::size_t bytes) const noexcept {
  constexpr std::size_t kPage = 4096;
  const std::size_t wanted = bytes + (bytes / 2);
  const std::size_t rounded = ((wanted + kPage - 1) / kPage) * kPage;
  return std::min(std::max(rounded, limits_.first), limits_.most);
}

std::size_t ByteRing::block_expected() const {
  if (expected_ == 0) {
    return 0;
  }
  // A quarter more: room the end leaves unused as the pieces go round it.
  constexpr std::size_t kPage = 4096;
  const std::size_t wanted = expected_ + (expected_ / 4);
  const std::size_t rounded = ((wanted + kPage - 1) / kPage) * kPage;
  return std::min(std::max(rounded, limits_.first), limits_.most);
}

bool ByteRing::replace_block(std::size_t size, std::shared_ptr<ring_detail::Block>& replaced) {
  // Not zeroed: every byte is written before it is read. Not had (a 32-bit process short
  // of room in one piece): the pieces get memory of their own instead, and it is counted.
  // NOLINTBEGIN(*-avoid-c-arrays,cppcoreguidelines-owning-memory): raw bytes, owned at once
  std::unique_ptr<std::byte[]> memory(limits_.allocate != nullptr ? limits_.allocate(size)
                                                                  : new (std::nothrow) std::byte[size]);
  // NOLINTEND(*-avoid-c-arrays,cppcoreguidelines-owning-memory)
  if (memory == nullptr) {
    ++figures_.refused;
    figures_.refused_size = size;
    return false;
  }
  replaced = std::move(block_);
  block_ = std::make_shared<ring_detail::Block>(std::move(memory), size, limits_.places);
  ++figures_.blocks;
  return true;
}

void ByteRing::tell(const Change& change) const noexcept {
  if (change.what != Change::What::None && limits_.told != nullptr) {
    limits_.told(change);
  }
}

void ByteRing::look(Clock::time_point now, std::shared_ptr<ring_detail::Block>& replaced, Change& change) {
  if (limits_.calm == Clock::duration::zero() || block_ == nullptr) {
    looked_ = now;
    return;
  }
  const Clock::duration calm =
      expected_ > 0 && limits_.calm_flowing > limits_.calm ? limits_.calm_flowing : limits_.calm;
  if (now - looked_ < calm) {
    return;
  }
  constexpr std::size_t kQuarter = 4;
  const std::size_t in_flight = block_->in_flight();
  high_ = std::max(high_, in_flight);
  recent_.note(now, high_);
  // What decides how small: the most in flight over `remember` (or since the last look).
  const std::size_t peak = std::max(high_, recent_.peak(now));
  const std::size_t expected = block_expected();
  const std::size_t before = block_->size();
  if (high_ * kQuarter < before && in_flight == 0 && expected == 0) {
    // Nothing in it: let go until pieces come again - in a block for the flow before.
    replaced = std::move(block_);
    next_ = block_for((std::max({was_high_, high_, peak}) * 4) / 3);
    ++figures_.idled;
    change = {.what = Change::What::Idled,
              .before = before,
              .after = 0,
              .in_flight = in_flight,
              .peak = peak,
              .expected = expected};
  } else if (peak * kQuarter < before) {
    // Twice what was in flight, at most - never less than the flow expects.
    const std::size_t smaller = std::max(block_for((peak * 4) / 3), expected);
    if (smaller < before && replace_block(smaller, replaced)) {
      ++figures_.shrunk;
      change = {.what = Change::What::Shrunk,
                .before = before,
                .after = smaller,
                .in_flight = in_flight,
                .peak = peak,
                .expected = expected};
    }
  }
  was_high_ = high_;
  high_ = block_ != nullptr ? block_->in_flight() : 0;
  looked_ = now;
}

bool ByteRing::grow(std::size_t bytes, Clock::time_point now, std::shared_ptr<ring_detail::Block>& outgrown,
                    Change& change) {
  // Outgrown (or none yet): a block half as large again as what is in flight, and than
  // the block it replaces. (Or at once as large as the flow expects to have in flight.)
  std::size_t size = std::max({block_for(bytes), next_, block_expected()});
  const bool had = block_ != nullptr;
  const std::size_t before = had ? block_->size() : 0;
  const std::size_t in_flight = had ? block_->in_flight() : 0;
  if (had) {
    size = std::max({block_for(in_flight + bytes), block_for(before), block_expected()});
  }
  if (size < bytes || !replace_block(size, outgrown)) {
    return false;
  }
  figures_.grown += had ? 1 : 0;
  change = {.what = had ? Change::What::Grown : Change::What::Made,
            .before = before,
            .after = size,
            .in_flight = in_flight,
            .peak = std::max(high_, in_flight),
            .expected = block_expected()};
  next_ = 0;
  high_ = 0;
  looked_ = now;
  return true;
}

RingBytes ByteRing::copy(std::span<const std::byte> bytes, Clock::time_point now) {
  if (bytes.empty()) {
    return {};
  }
  moved::add(moved::Stage::FrameRing, bytes.size());
  std::shared_ptr<ring_detail::Block> block;
  std::shared_ptr<ring_detail::Block> replaced;  // let go after the lock (they may go with it)
  std::shared_ptr<ring_detail::Block> outgrown;
  ring_detail::Block::Placed placed;
  Change looked;  // (told after the lock)
  Change grew;
  {
    const MutexLock lock(mutex_);
    ++figures_.pieces;
    if (bytes.size() <= limits_.most) {
      look(now, replaced, looked);
      if (block_ != nullptr) {
        placed = block_->place(bytes.size());
      }
      if (!placed.ok && grow(bytes.size(), now, outgrown, grew)) {
        placed = block_->place(bytes.size());
      }
      if (placed.ok) {
        block = block_;
        const std::size_t in_flight = block_->in_flight();
        high_ = std::max(high_, in_flight);
        figures_.most_in_flight = std::max(figures_.most_in_flight, in_flight);
      }
    }
    if (!placed.ok) {
      ++figures_.own;
    }
  }
  tell(looked);
  tell(grew);
  if (!placed.ok) {
    return RingBytes(std::vector<std::byte>(bytes.begin(), bytes.end()));
  }
  std::ranges::copy(bytes, placed.room.begin());
  return {std::move(block), placed.place, placed.room};
}

void ByteRing::tend(Clock::time_point now) {
  std::shared_ptr<ring_detail::Block> replaced;  // let go after the lock
  Change change;
  {
    const MutexLock lock(mutex_);
    look(now, replaced, change);
  }
  tell(change);
}

void ByteRing::expect(std::size_t bytes) {
  const MutexLock lock(mutex_);
  expected_ = bytes;
}

void ByteRing::let_go_all() {
  std::shared_ptr<ring_detail::Block> going;  // let go after the lock
  Change change;
  {
    const MutexLock lock(mutex_);
    if (block_ != nullptr) {
      change = {.what = Change::What::LetGo,
                .before = block_->size(),
                .after = 0,
                .in_flight = block_->in_flight(),
                .peak = high_,
                .expected = block_expected()};
    }
    going = std::move(block_);
    high_ = 0;
    next_ = 0;
  }
  tell(change);
}

ByteRing::Figures ByteRing::figures() const {
  const MutexLock lock(mutex_);
  Figures now = figures_;
  now.block = block_ != nullptr ? block_->size() : 0;
  now.expected = expected_;
  return now;
}

}  // namespace foc
