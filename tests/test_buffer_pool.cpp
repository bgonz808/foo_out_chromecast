#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/diagnostics/own_heap.h"
#include "core/memory/buffer_pool.h"
#include "testing.h"

namespace {

using foc::BufferPool;
using Pool = BufferPool<std::byte>;

// A buffer with exactly this much room.
std::vector<std::byte> with_room(std::size_t room) {
  std::vector<std::byte> buffer;
  buffer.reserve(room);
  return buffer;
}

std::uint64_t allocations() {
  return foc::own_heap::figures().allocations;
}

// A buffer given back comes back at the next take it has room for: the same memory.
FOC_TEST(buffer_pool_gives_back_what_it_kept) {
  Pool pool({.spares = 4, .largest = 1U << 20U, .idle_takes = 0});
  std::vector<std::byte> first = pool.take(1000);
  FOC_CHECK(first.empty() && first.capacity() >= 1000);
  const std::byte* memory = first.data();
  first.resize(1000);
  pool.give(std::move(first));
  std::vector<std::byte> again = pool.take(900);
  FOC_CHECK(again.data() == memory && again.empty());
  const Pool::Figures figures = pool.figures();
  FOC_CHECK(figures.made == 1 && figures.reused == 1 && figures.kept == 0);
}

// A new buffer has a quarter more room than asked, so a slightly larger next frame fits;
// rounded up to a page, but never past `largest`.
FOC_TEST(buffer_pool_makes_room_to_spare) {
  const Pool pool({.spares = 4, .largest = 1U << 20U, .idle_takes = 0});
  FOC_CHECK(pool.room_for(16000) == 20480);
  FOC_CHECK(pool.room_for(0) == 0);
  const Pool small({.spares = 4, .largest = 10000, .idle_takes = 0});
  FOC_CHECK(small.room_for(9000) == 10000);
  FOC_CHECK(small.room_for(12000) == 12000);  // larger than kept buffers ever are: as asked
}

// The smallest buffer with room enough is taken: a keyframe's large one waits for the
// next keyframe instead of carrying a small frame.
FOC_TEST(buffer_pool_takes_the_smallest_that_fits) {
  Pool pool({.spares = 4, .largest = 1U << 20U, .idle_takes = 0});
  pool.give(with_room(500000));
  pool.give(with_room(20000));
  pool.give(with_room(40000));
  FOC_CHECK(pool.take(15000).capacity() == 20000);
  FOC_CHECK(pool.take(300000).capacity() == 500000);
  FOC_CHECK(pool.take(60000).capacity() >= 60000);  // none left that fits: a new one
  FOC_CHECK(pool.figures().kept == 1 && pool.figures().made == 1);
}

// Never kept: a buffer past `largest`, or one more than `spares` (then the smallest goes).
FOC_TEST(buffer_pool_keeps_within_its_limits) {
  Pool pool({.spares = 2, .largest = 100000, .idle_takes = 0});
  pool.give(with_room(200000));
  FOC_CHECK(pool.figures().kept == 0 && pool.figures().let_go == 1);
  pool.give(with_room(1000));
  pool.give(with_room(3000));
  pool.give(with_room(2000));  // full: the 1000 goes
  Pool::Figures figures = pool.figures();
  FOC_CHECK(figures.kept == 2 && figures.kept_bytes == 5000 && figures.let_go == 2);
  pool.give(with_room(500));  // smaller than all kept: it goes itself
  figures = pool.figures();
  FOC_CHECK(figures.kept == 2 && figures.kept_bytes == 5000 && figures.let_go == 3);
  pool.give(std::vector<std::byte>{});  // nothing to keep
  FOC_CHECK(pool.figures().let_go == 3);
}

// A buffer nobody took for `idle_takes` takes is freed: what a passing burst needed
// does not stay. One in use - the keyframe's, taken every so often - stays.
FOC_TEST(buffer_pool_lets_idle_buffers_go) {
  Pool pool({.spares = 8, .largest = 1U << 20U, .idle_takes = 10});
  pool.give(with_room(400000));  // a keyframe's
  pool.give(with_room(8000));    // two a burst left behind; the small frames need one
  pool.give(with_room(8000));
  for (int frame = 0; frame < 30; ++frame) {
    const bool key = frame % 8 == 0;
    std::vector<std::byte> buffer = pool.take(key ? 300000 : 5000);
    buffer.resize(key ? 300000 : 5000);
    pool.give(std::move(buffer));
  }
  const Pool::Figures figures = pool.figures();
  FOC_CHECK(figures.let_go == 1);  // the burst's spare one
  FOC_CHECK(figures.kept == 2);    // the keyframe's, and the one the small frames share
  FOC_CHECK(figures.made == 0);
  FOC_CHECK(figures.kept_bytes == 408000);
}

// Frames growing - every kept buffer too small - get buffers twice as large, so that
// the frames a second or two later still fit (a spectrogram filling the screen grew its
// frames 600 B to 20 KB in seven seconds and missed on every take, measured).
FOC_TEST(buffer_pool_gives_growing_frames_more_room) {
  Pool fresh({.spares = 8, .largest = 1U << 20U, .idle_takes = 0});
  FOC_CHECK(fresh.take(20000).capacity() == 28672);  // a quarter more, to a page
  FOC_CHECK(fresh.figures().made_rising == 0);
  Pool growing({.spares = 8, .largest = 1U << 20U, .idle_takes = 0});
  growing.give(with_room(10000));
  FOC_CHECK(growing.take(20000).capacity() == 40960);  // twice, to a page
  FOC_CHECK(growing.figures().made_rising == 1 && growing.figures().made_beside == 1);
}

// The kept never hold more than `most_bytes`: one given past it takes the smallest one's
// place only if that keeps within it, and goes otherwise.
FOC_TEST(buffer_pool_keeps_within_its_bytes) {
  Pool pool({.spares = 8, .largest = 1U << 20U, .most_bytes = 10000, .idle_takes = 0});
  pool.give(with_room(4096));
  pool.give(with_room(4096));
  pool.give(with_room(4096));  // 12288 would be past it: this one goes
  FOC_CHECK(pool.figures().kept_bytes == 8192 && pool.figures().let_go_full == 1);
  pool.give(with_room(6000));  // in a 4096's place: 10096, still past it
  FOC_CHECK(pool.figures().kept_bytes == 8192 && pool.figures().let_go_full == 2);
  pool.give(with_room(5000));  // in a 4096's place: 9096
  FOC_CHECK(pool.figures().kept_bytes == 9096 && pool.figures().kept == 2);
  pool.give(with_room(20000));  // past it alone
  FOC_CHECK(pool.figures().let_go_large == 1 && pool.figures().kept_bytes == 9096);
  FOC_CHECK(pool.take(4000).capacity() == 4096 && pool.figures().kept_bytes == 5000);
}

// A small frame is not given a buffer four times its size: that is a large frame's, and
// would leave the next large frame to make one (measured in the picture test: three in
// four frames ~600 B - a picture held - the rest ~15 KB; a quarter of the takes missed).
FOC_TEST(buffer_pool_small_frames_leave_large_buffers_alone) {
  Pool pool({.spares = 8, .largest = 1U << 20U, .idle_takes = 0});
  pool.give(with_room(20480));
  const std::vector<std::byte> small = pool.take(600);
  FOC_CHECK(small.capacity() == 4096 && pool.figures().made == 1 && pool.figures().kept == 1);
  FOC_CHECK(pool.take(15000).capacity() == 20480);  // still there for the large one
}

// That flow - held pictures small, changed ones large, a keyframe a second, sent a second
// at a time with two seconds in flight - once warm takes every buffer from those kept.
FOC_TEST(buffer_pool_mixed_flow_reuses_its_buffers) {
  constexpr std::size_t kFps = 60;
  Pool pool({.spares = (kFps * 3 / 2) + 4, .largest = 1U << 22U, .idle_takes = std::uint64_t{kFps} * 3});
  std::vector<std::vector<std::byte>> in_flight;
  in_flight.reserve(kFps * 3);
  std::size_t frame = 0;
  const auto run = [&](std::size_t frames) {
    for (std::size_t count = 0; count < frames; ++count, ++frame) {
      std::size_t size = 600;
      if (frame % kFps == 0) {
        size = 140000;
      } else if (frame % 4 == 0) {
        size = 13000 + ((frame * 7919) % 8000);
      }
      std::vector<std::byte> bytes = pool.take(size);
      bytes.resize(size);
      in_flight.push_back(std::move(bytes));
      if (in_flight.size() == 2 * kFps) {  // a fragment's worth goes, the next stays in flight
        for (std::size_t at = 0; at < kFps; ++at) {
          pool.give(std::move(in_flight[at]));
        }
        in_flight.erase(in_flight.begin(), in_flight.begin() + kFps);
      }
    }
  };
  run(kFps * 20);  // warm
  const Pool::Figures warm = pool.figures();
  run(kFps * 60);
  const Pool::Figures after = pool.figures();
  const std::uint64_t takes = (after.reused + after.made) - (warm.reused + warm.made);
  FOC_CHECK((after.made - warm.made) * 100 <= takes);  // at least 99 % taken again
  FOC_CHECK(after.kept_bytes < 2'000'000);
}

// With nothing flowing (no stream), every kept buffer goes back to the heap at once - and
// the pool takes buffers again afterwards as before.
FOC_TEST(buffer_pool_lets_all_go_when_nothing_flows) {
  Pool pool({.spares = 8, .largest = 1U << 20U, .idle_takes = 0});
  pool.give(with_room(40000));
  pool.give(with_room(8000));
  const std::int64_t held = foc::own_heap::figures().bytes;
  pool.let_go_all();
  FOC_CHECK(pool.figures().kept == 0 && pool.figures().kept_bytes == 0 && pool.figures().let_go == 2);
  FOC_CHECK(held - foc::own_heap::figures().bytes >= 48000);  // freed, not just forgotten
  pool.give(with_room(8000));
  FOC_CHECK(pool.take(6000).capacity() == 8000);
}

// The point of it: frame after frame, once warm, not one allocation.
FOC_TEST(buffer_pool_steady_flow_allocates_nothing) {
  Pool pool({.spares = 64, .largest = 1U << 20U, .idle_takes = 240});
  std::vector<std::vector<std::byte>> in_flight;
  in_flight.reserve(64);
  // Frames of varying size (a keyframe every 60), sent in fragments of 30.
  const auto run = [&](int frames) {
    for (int frame = 0; frame < frames; ++frame) {
      const std::size_t size =
          frame % 60 == 0 ? 400000 : 12000 + static_cast<std::size_t>((frame * 7919) % 9000);
      std::vector<std::byte> bytes = pool.take(size);
      bytes.resize(size);
      in_flight.push_back(std::move(bytes));
      if (in_flight.size() == 30) {
        for (std::vector<std::byte>& done : in_flight) {
          pool.give(std::move(done));
        }
        in_flight.clear();
      }
    }
  };
  run(600);  // warm
  const std::uint64_t before = allocations();
  run(600);
  FOC_CHECK_HEAP(allocations() - before == 0);
  FOC_CHECK(pool.figures().kept_bytes < 2'000'000);  // ~30 small frames' and a keyframe's room
}

// A skip, as the sound's pieces see it: the device's lead of sound arrives at once, a
// dozen pieces out before any comes back. Counted (most_out), and a pool with room to keep
// that many makes none anew at the next skip - one keeping 8 made 4 again every time.
FOC_TEST(buffer_pool_counts_what_is_out_and_keeps_a_skips_worth) {
  constexpr std::size_t kPiece = 192000;  // half a second of 48 kHz stereo, as floats' bytes
  constexpr std::size_t kOut = 12;
  const auto skips = [&](std::size_t spares) {
    Pool pool({.spares = spares, .largest = 1U << 20U, .idle_takes = 256});
    std::vector<std::vector<std::byte>> out;
    out.reserve(kOut);
    std::uint64_t made_after_the_first = 0;
    for (int skip = 0; skip < 5; ++skip) {
      const std::uint64_t made = pool.figures().made;
      for (std::size_t piece = 0; piece < kOut; ++piece) {
        out.push_back(pool.take(kPiece));
      }
      FOC_CHECK(pool.figures().out == kOut);
      for (std::vector<std::byte>& back : out) {
        pool.give(std::move(back));
      }
      out.clear();
      made_after_the_first += skip > 0 ? pool.figures().made - made : 0;
    }
    FOC_CHECK(pool.figures().most_out == kOut && pool.figures().out == 0);
    return made_after_the_first;
  };
  FOC_CHECK(skips(8) == std::uint64_t{4} * (kOut - 8));
  FOC_CHECK(skips(24) == 0);
}

}  // namespace
