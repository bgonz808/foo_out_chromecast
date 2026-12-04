// Buffers kept for reuse.
//
// A buffer filled anew for every frame - a picture as the encoder gave it, a piece of
// sound on its way to the visualizer - would otherwise be asked of the heap and given
// back sixty times a second: each time a lock, a search of the heap's free lists, and,
// for a block past a few hundred KB, fresh pages the system must zero and fault in.
// Handed back here instead, a buffer is emptied and kept, its memory with it, and the
// next take of a size it has room for gets it again.
//
// Kept to what the flow needs now, not to what it once reached:
// - A take gets the smallest kept buffer with room enough, and none with four times the
//   room it needs: a large one is saved for the next large frame (a keyframe, a picture
//   that changed), not used up by small ones (a picture held).
// - A new buffer is made a quarter larger than asked, rounded up to a page, so that the
//   next frame - a little larger - still fits. When the kept ones were all too small the
//   frames are growing (a spectrogram filling the screen: 600 B to 20 KB in seven
//   seconds, measured), and it is made twice as large: in that climb the last second
//   made 2 new buffers, against 45 with half as large again.
// - A buffer with room for more than `largest` is never kept: a one-off is freed.
// - At most `spares` are kept, holding at most `most_bytes`: given one more, the
//   smallest kept makes way for it if that keeps within both, or it goes itself.
// - One left unused while `idle_takes` others were taken is let go (one a take): memory
//   the flow needed once and no longer does goes back. With no flow at all, the owner
//   lets every one go (let_go_all).
//
// Any thread: a lock of its own, held for a few comparisons. A buffer is freed after
// the lock is let go, never under it.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "core/sync.h"

namespace foc {

template <class T>
class BufferPool {
 public:
  struct Limits {
    std::size_t spares = 0;   // buffers kept at most
    std::size_t largest = 0;  // elements: a buffer with room for more is not kept
    std::size_t most_bytes = std::numeric_limits<std::size_t>::max();  // the kept buffers' room, in all
    std::uint64_t idle_takes = 0;  // takes a kept buffer may sit through unused (0: any number)
  };
  struct Figures {
    std::uint64_t reused = 0;        // takes answered with a kept buffer
    std::uint64_t made = 0;          // takes that made a new one
    std::uint64_t made_beside = 0;   // of those, while buffers were kept (none fitted)
    std::uint64_t made_rising = 0;   // of those, with all kept too small (twice as large)
    std::uint64_t let_go = 0;        // buffers freed, in all:
    std::uint64_t let_go_full = 0;   //   given back with the kept at a limit (it, or the smallest kept)
    std::uint64_t let_go_idle = 0;   //   kept and left unused
    std::uint64_t let_go_large = 0;  //   given back with room past `largest` (or `most_bytes`)
    std::size_t kept = 0;            // kept now
    std::size_t kept_bytes = 0;
    std::size_t out = 0;       // taken and not given back, now
    std::size_t most_out = 0;  //   at most: more than `spares` is a pool too small for the flow
  };

  explicit BufferPool(Limits limits) : limits_(limits) { spares_.reserve(limits.spares); }

  // An empty buffer with room for `size` elements at least.
  [[nodiscard]] std::vector<T> take(std::size_t size) FOC_EXCLUDES(mutex_) {
    std::vector<T> idle;  // let go here, after the lock
    bool rising = false;
    {
      const MutexLock lock(mutex_);
      ++takes_;
      ++out_;
      figures_.most_out = std::max(figures_.most_out, out_);
      idle = idle_one();
      // Of those with room enough the smallest; of equals the one given back last (its
      // memory still in the cache; the others are left to go idle and be let go). Never
      // one with room for more than kMostWaste times the size (or a page): a small frame
      // given a large frame's buffer leaves the next large frame without one - a new one
      // made, and a small one let go when the kept are too many, each time round.
      const std::size_t most_room = std::max(size * kMostWaste, kGrain);
      auto best = spares_.end();
      bool smaller_only = !spares_.empty();
      for (auto spare = spares_.begin(); spare != spares_.end(); ++spare) {
        const std::size_t room = spare->buffer.capacity();
        smaller_only = smaller_only && room < size;
        if (room < size || room > most_room) {
          continue;
        }
        if (best == spares_.end() || room < best->buffer.capacity() ||
            (room == best->buffer.capacity() && spare->since > best->since)) {
          best = spare;
        }
      }
      if (best != spares_.end()) {
        std::vector<T> buffer = std::move(best->buffer);
        kept_bytes_ -= buffer.capacity() * sizeof(T);
        spares_.erase(best);
        ++figures_.reused;
        return buffer;
      }
      rising = smaller_only;
      ++figures_.made;
      figures_.made_beside += spares_.empty() ? 0 : 1;
      figures_.made_rising += rising ? 1 : 0;
    }
    std::vector<T> buffer;
    buffer.reserve(room_for(size, rising));
    return buffer;
  }

  // A buffer done with (its contents are not wanted): kept for a later take, or freed.
  void give(std::vector<T>&& buffer) FOC_EXCLUDES(mutex_) {
    std::vector<T> going = std::move(buffer);
    going.clear();
    if (going.capacity() == 0) {
      return;
    }
    const std::size_t bytes = going.capacity() * sizeof(T);
    const MutexLock lock(mutex_);  // (after `going`: let go before it is freed)
    out_ -= out_ > 0 ? 1 : 0;
    if (going.capacity() > limits_.largest || bytes > limits_.most_bytes || limits_.spares == 0) {
      ++figures_.let_go;
      ++figures_.let_go_large;
      return;
    }
    if (spares_.size() < limits_.spares && kept_bytes_ + bytes <= limits_.most_bytes) {
      spares_.push_back(Spare{.buffer = std::move(going), .since = takes_});
      kept_bytes_ += bytes;
      return;
    }
    // At a limit: the smallest kept makes way, if it is smaller and that keeps within
    // the bytes; otherwise this one goes.
    ++figures_.let_go;
    ++figures_.let_go_full;
    const auto smallest =
        std::ranges::min_element(spares_, {}, [](const Spare& spare) { return spare.buffer.capacity(); });
    if (smallest == spares_.end()) {
      return;
    }
    const std::size_t smallest_bytes = smallest->buffer.capacity() * sizeof(T);
    if (smallest_bytes >= bytes || kept_bytes_ - smallest_bytes + bytes > limits_.most_bytes) {
      return;
    }
    std::swap(smallest->buffer, going);  // the smaller one goes
    smallest->since = takes_;
    kept_bytes_ = kept_bytes_ - smallest_bytes + bytes;
  }

  // Every kept buffer freed: nothing flows now (no stream), and memory waits for nothing.
  void let_go_all() FOC_EXCLUDES(mutex_) {
    std::vector<Spare> going;
    going.reserve(limits_.spares);  // (the list's own memory, given to spares_ in the swap)
    {
      const MutexLock lock(mutex_);
      going.swap(spares_);
      figures_.let_go += going.size();
      figures_.let_go_idle += going.size();
      kept_bytes_ = 0;
    }
  }  // (freed here, the lock let go)

  [[nodiscard]] Figures figures() const FOC_EXCLUDES(mutex_) {
    const MutexLock lock(mutex_);
    Figures now = figures_;
    now.kept = spares_.size();
    now.kept_bytes = kept_bytes_;
    now.out = out_;
    return now;
  }

  // The room a new buffer is made with for `size` elements; `rising`: frames are growing
  // (twice the size then).
  [[nodiscard]] std::size_t room_for(std::size_t size, bool rising = false) const noexcept {
    constexpr std::size_t kQuarter = 4;
    const std::size_t wanted = rising ? size * 2 : size + (size / kQuarter);
    const std::size_t rounded = ((wanted + kGrain - 1) / kGrain) * kGrain;
    return std::max(size, std::min(rounded, limits_.largest));
  }

 private:
  static constexpr std::size_t kPage = 4096;
  static constexpr std::size_t kGrain = std::max<std::size_t>(kPage / sizeof(T), 1);  // elements
  static constexpr std::size_t kMostWaste = 4;

  struct Spare {
    std::vector<T> buffer;
    std::uint64_t since = 0;  // the takes counted when it was given back
  };

  // The kept buffer that has sat unused longest, if that is longer than allowed: taken
  // out, to be freed by the caller once the lock is let go.
  [[nodiscard]] std::vector<T> idle_one() FOC_REQUIRES(mutex_) {
    if (limits_.idle_takes == 0 || spares_.empty()) {
      return {};
    }
    const auto oldest = std::ranges::min_element(spares_, {}, &Spare::since);
    if (takes_ - oldest->since <= limits_.idle_takes) {
      return {};
    }
    std::vector<T> idle = std::move(oldest->buffer);
    kept_bytes_ -= idle.capacity() * sizeof(T);
    spares_.erase(oldest);
    ++figures_.let_go;
    ++figures_.let_go_idle;
    return idle;
  }

  Limits limits_;
  mutable Mutex mutex_;
  std::vector<Spare> spares_ FOC_GUARDED_BY(mutex_);
  std::size_t kept_bytes_ FOC_GUARDED_BY(mutex_) = 0;
  std::uint64_t takes_ FOC_GUARDED_BY(mutex_) = 0;
  std::size_t out_ FOC_GUARDED_BY(mutex_) = 0;
  Figures figures_ FOC_GUARDED_BY(mutex_);
};

}  // namespace foc
