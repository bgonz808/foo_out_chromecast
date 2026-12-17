// Bytes kept one after another in one block, for data that comes and goes in order:
// encoded frames, from the encoder to the fragment they are copied into.
//
// A buffer per frame has to fit the frame. Encoded frames differ tenfold from one to the
// next (a keyframe, a picture that changed, a picture held), and while a picture fills
// the screen every frame is larger than the last: a pool of buffers (0.0.78) made one in
// twenty anew, and one in five while the picture grew - each a block the heap had given
// back to the system, its pages faulted in again (~300 page faults a second, measured,
// for the minute a 2160p spectrogram takes to fill the screen). Written one after
// another into one block instead, a frame needs no buffer of its own and nothing has to
// fit: the block holds what is in flight, whatever the sizes. (Replayed from three real
// streams: 5 to 8 blocks made in all, against 164 to 285 pool buffers, holding on
// average a quarter less.)
//
// The block grows when what is in flight outgrows it: a new block half as large again as
// what was in flight (and than the block), the old one let go once its last piece is -
// pieces never move. A flow that says what it will have in flight (expect) gets a block
// that large at once instead: a stream whose in-flight rises for a minute (the device's
// lead deepening) made 11 blocks one after another, 256 KB to 30 MB - 75 MB committed for
// one session (measured 2026-12-04). It is made smaller when what was in flight stayed under a quarter
// of it for `calm`: back to twice that, or - nothing in it - let go until pieces come
// again (a picture held: no frames are made), when they get one as large as the flow
// before the calm wanted. Growing is at once, shrinking slow, and
// a quarter apart, so that a stream that swings does not make block after block. With
// `remember`, slower still: a block is made smaller only when the most in flight over that
// span stayed under a quarter of it - a picture busy now and then (a cast's bitrate swings
// with what it shows) keeps one block, and still gives the room back once it has been
// quiet that long (recent_peak.h; the user, 2026-12-06). A
// piece larger than `most`, one more than a block has places for, or one for which no
// block could be had, gets memory of its own, as every frame did before.
//
// Any thread. Pieces may be let go in any order, by any thread, without a lock; their
// room is used again once every piece before them is let go too.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "core/attributes.h"
#include "core/memory/recent_peak.h"
#include "core/sync.h"

namespace foc {

namespace ring_detail {
class Block;
}  // namespace ring_detail

// Bytes in a ByteRing's block (or of their own): moved, never copied; let go when this
// goes.
class RingBytes {
 public:
  RingBytes() = default;
  // Bytes of their own, in no ring.
  explicit RingBytes(std::vector<std::byte> own) noexcept;
  RingBytes(const RingBytes&) = delete;
  RingBytes& operator=(const RingBytes&) = delete;
  RingBytes(RingBytes&& other) noexcept;
  RingBytes& operator=(RingBytes&& other) noexcept;
  ~RingBytes();

  [[nodiscard]] std::span<const std::byte> view() const noexcept { return bytes_; }
  [[nodiscard]] const std::byte* data() const noexcept { return bytes_.data(); }
  [[nodiscard]] std::size_t size() const noexcept { return bytes_.size(); }
  [[nodiscard]] bool empty() const noexcept { return bytes_.empty(); }
  [[nodiscard]] auto begin() const noexcept { return bytes_.begin(); }
  [[nodiscard]] auto end() const noexcept { return bytes_.end(); }
  [[nodiscard]] std::byte operator[](std::size_t index) const noexcept { return bytes_[index]; }
  [[nodiscard]] bool in_ring() const noexcept { return block_ != nullptr; }
  void reset() noexcept;  // let go now

 private:
  friend class ByteRing;
  // (`bytes`: in `block`, which this keeps.)
  RingBytes(std::shared_ptr<ring_detail::Block> block, std::size_t place,
            std::span<const std::byte> bytes FOC_LIFETIMEBOUND) noexcept;

  std::shared_ptr<ring_detail::Block> block_;
  std::size_t place_ = 0;  // its place in the block's list of pieces
  std::vector<std::byte> own_;
  std::span<const std::byte> bytes_;
};

class ByteRing {
 public:
  using Clock = std::chrono::steady_clock;
  // Where a block's memory comes from: tests refuse some to try the way round.
  using Allocate = std::byte* (*)(std::size_t size) noexcept;
  // A block made, made larger or smaller, or let go - told as it happens, so that a
  // trace names it (the user, 2026-12-06: page-fault blips after "Memory" fell 34 MB; a
  // block made smaller has its new pages touched once as pieces fill it).
  struct Change {
    enum class What : std::uint8_t { None, Made, Grown, Shrunk, Idled, LetGo };
    What what = What::None;
    std::size_t before = 0;     // the block's size before (0: none)
    std::size_t after = 0;      // and after (0: none)
    std::size_t in_flight = 0;  // bytes in the block before
    std::size_t peak = 0;       // the most in flight over `remember` (or since the last look)
    std::size_t expected = 0;   // the block the flow says it needs (0: it does not say)
  };
  // Called after the lock, on the thread that made the change: no locks of the ring's.
  using Told = void (*)(const Change& change) noexcept;
  struct Limits {
    std::size_t first = 0;           // bytes: the first block
    std::size_t most = 0;            // bytes: no block larger (a piece larger gets memory of its own)
    std::size_t places = 0;          // pieces one block holds at once, at most
    Clock::duration calm{};          // under a quarter of the block this long: made smaller (zero: never)
    Clock::duration calm_flowing{};  // the same while the flow expects something (zero: `calm`): a
                                     // block made again costs more than one kept a while longer
    Clock::duration remember{};      // the most in flight over this long decides how small a block
                                     // is made (zero: since the last look only); a block with nothing
                                     // in it is let go after `calm` all the same
    Allocate allocate = nullptr;     // (tests) none: new (std::nothrow)
    Told told = nullptr;             // each Change (none: not told)
  };
  struct Figures {
    std::uint64_t pieces = 0;        // copies made
    std::uint64_t own = 0;           // of those, in memory of their own (too large, no place, refused)
    std::uint64_t refused = 0;       // blocks whose memory could not be had (a 32-bit process
                                     // short of room in one piece): a sign to make them smaller
    std::size_t refused_size = 0;    // the last block refused, its size
    std::uint64_t blocks = 0;        // blocks made, in all:
    std::uint64_t grown = 0;         //   larger, outgrown
    std::uint64_t shrunk = 0;        //   smaller, after a calm
    std::uint64_t idled = 0;         // blocks let go after a calm with nothing in them
    std::size_t block = 0;           // the block's size now (0: none)
    std::size_t most_in_flight = 0;  // bytes in the block at once, at most
    std::size_t expected = 0;        // bytes the flow says it will have in flight
  };

  explicit ByteRing(Limits limits) noexcept;

  // A copy of `bytes`: in the block if there is room (made larger if not); else in memory
  // of its own.
  [[nodiscard]] RingBytes copy(std::span<const std::byte> bytes, Clock::time_point now = Clock::now())
      FOC_EXCLUDES(mutex_);
  // Now and then (once a second), from whoever owns it: a block too large through a calm
  // is made smaller even while no pieces come.
  void tend(Clock::time_point now = Clock::now()) FOC_EXCLUDES(mutex_);
  // Nothing flows now: the block is let go (once its last piece is).
  void let_go_all() FOC_EXCLUDES(mutex_);
  // What the flow will have in flight, in bytes (0: it does not know, or it stopped),
  // from its owner once a second: a block outgrown is made that large (and a quarter) at
  // once, and none is made smaller than that after a calm.
  void expect(std::size_t bytes) FOC_EXCLUDES(mutex_);
  [[nodiscard]] Figures figures() const FOC_EXCLUDES(mutex_);

  // The size a block is made with for `bytes` in flight: half as large again, in whole
  // pages, within first and most.
  [[nodiscard]] std::size_t block_for(std::size_t bytes) const noexcept;

 private:
  // After a calm: a block too large is made smaller, or let go; `replaced` is let go by
  // the caller after the lock, and `change` told then.
  void look(Clock::time_point now, std::shared_ptr<ring_detail::Block>& replaced, Change& change)
      FOC_REQUIRES(mutex_);
  // A change to whoever wants it (Limits::told), outside the lock.
  void tell(const Change& change) const noexcept FOC_EXCLUDES(mutex_);
  // No room for `bytes` (or no block yet): a larger block made, the one there was put in
  // `outgrown` (let go by the caller after the lock), `change` told then. False: its
  // memory could not be had.
  [[nodiscard]] bool grow(std::size_t bytes, Clock::time_point now,
                          std::shared_ptr<ring_detail::Block>& outgrown, Change& change) FOC_REQUIRES(mutex_);
  // A new block of `size` for the pieces to come, the one there was put in `replaced` (to
  // be let go after the lock). False: its memory could not be had (counted).
  [[nodiscard]] bool replace_block(std::size_t size, std::shared_ptr<ring_detail::Block>& replaced)
      FOC_REQUIRES(mutex_);
  // The block for what the flow expects (0: nothing expected).
  [[nodiscard]] std::size_t block_expected() const FOC_REQUIRES(mutex_);

  // The span `remember` in slots: the peak forgets in tenths of it.
  static constexpr std::size_t kRememberSlots = 10;

  const Limits limits_;
  mutable Mutex mutex_;
  std::shared_ptr<ring_detail::Block> block_ FOC_GUARDED_BY(mutex_);
  std::size_t high_ FOC_GUARDED_BY(mutex_) = 0;               // in flight, at most, since the last look
  RecentPeak<kRememberSlots> recent_ FOC_GUARDED_BY(mutex_);  // the same over `remember`
  std::size_t was_high_ FOC_GUARDED_BY(mutex_) = 0;           // the same, the look before
  Clock::time_point looked_ FOC_GUARDED_BY(mutex_);
  std::size_t next_ FOC_GUARDED_BY(mutex_) = 0;      // the next block's size, after one was let go idle
  std::size_t expected_ FOC_GUARDED_BY(mutex_) = 0;  // see expect
  Figures figures_ FOC_GUARDED_BY(mutex_);
};

}  // namespace foc
