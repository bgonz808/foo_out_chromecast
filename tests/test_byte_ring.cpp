#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <new>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "core/diagnostics/own_heap.h"
#include "core/memory/buffer_pool.h"
#include "core/memory/byte_ring.h"
#include "core/sync.h"
#include "testing.h"

namespace {

using foc::ByteRing;
using foc::RingBytes;
using Clock = ByteRing::Clock;
using std::chrono::seconds;

std::uint64_t allocations() {
  return foc::own_heap::figures().allocations;
}

// `size` bytes, each telling where it is and whose (so that a piece written over shows).
std::vector<std::byte> bytes_of(std::size_t size, std::uint32_t whose) {
  std::vector<std::byte> bytes(size);
  for (std::size_t at = 0; at < size; ++at) {
    bytes[at] = static_cast<std::byte>((at * 31U) + (std::size_t{whose} * 7U));
  }
  return bytes;
}

bool holds(const RingBytes& piece, std::size_t size, std::uint32_t whose) {
  if (piece.size() != size) {
    return false;
  }
  for (std::size_t at = 0; at < size; ++at) {
    if (piece[at] != static_cast<std::byte>((at * 31U) + (std::size_t{whose} * 7U))) {
      return false;
    }
  }
  return true;
}

ByteRing::Limits limits(std::size_t first, std::size_t most = std::size_t{1} << 24U) {
  return {.first = first, .most = most, .places = 256, .calm = seconds(10)};
}

// A piece is the bytes it was given, in the ring's block; let go, its room is the next
// piece's: the same block, frame after frame, and nothing allocated once warm.
FOC_TEST(byte_ring_pieces_go_round_in_one_block) {
  ByteRing ring(limits(1U << 16U));
  const std::vector<std::byte> source = bytes_of(3000, 1);
  std::deque<RingBytes> in_flight;
  for (int count = 0; count < 40; ++count) {  // warm: the block, the queue's own memory
    in_flight.push_back(ring.copy(source));
    if (in_flight.size() > 8) {
      in_flight.pop_front();
    }
  }
  const std::uint64_t before = allocations();
  for (int count = 0; count < 2000; ++count) {
    in_flight.push_back(ring.copy(source));
    FOC_CHECK(in_flight.back().in_ring() && holds(in_flight.back(), 3000, 1));
    if (in_flight.size() > 8) {
      in_flight.pop_front();
    }
  }
  FOC_CHECK_HEAP(allocations() == before);
  FOC_CHECK(ring.figures().blocks == 1 && ring.figures().own == 0);
}

// Pieces let go out of order: the room is used again only once every piece before is
// gone too, and no piece is ever written over.
FOC_TEST(byte_ring_lets_go_in_any_order) {
  ByteRing ring(limits(8192, 8192));
  RingBytes first = ring.copy(bytes_of(3000, 1));
  RingBytes second = ring.copy(bytes_of(3000, 2));
  second.reset();                                  // the newer one first: its room waits behind the older
  RingBytes third = ring.copy(bytes_of(3000, 3));  // the end: 6000-8192 has 2192 - goes round? no room
  FOC_CHECK(!third.in_ring() || holds(first, 3000, 1));
  first.reset();  // now both gone: all the room is free
  RingBytes fourth = ring.copy(bytes_of(3000, 4));
  FOC_CHECK(fourth.in_ring() && holds(fourth, 3000, 4) && holds(third, 3000, 3));
}

// Round the end: with the oldest pieces gone, a piece that has no room at the end goes
// to the start, and the pieces still in flight keep their bytes.
FOC_TEST(byte_ring_goes_round_the_end) {
  ByteRing ring(limits(10000, 10000));
  std::deque<RingBytes> pieces;
  for (std::uint32_t whose = 0; whose < 3; ++whose) {
    pieces.push_back(ring.copy(bytes_of(3000, whose)));  // 0-9000
  }
  pieces.pop_front();                              // 0-3000 free
  pieces.push_back(ring.copy(bytes_of(2500, 7)));  // round: 0-2500
  FOC_CHECK(pieces.back().in_ring() && ring.figures().blocks == 1);
  FOC_CHECK(holds(pieces[0], 3000, 1) && holds(pieces[1], 3000, 2) && holds(pieces[2], 2500, 7));
  pieces.push_back(ring.copy(bytes_of(1000, 8)));  // 2500-3000 has 500: the block is outgrown
  FOC_CHECK(ring.figures().grown == 1 && holds(pieces[0], 3000, 1) && holds(pieces[3], 1000, 8));
}

// Outgrown: a new block half as large again as what is in flight (and as the block); the
// pieces in the old one stay as they are, and the old block goes with its last piece.
FOC_TEST(byte_ring_grows_and_lets_the_old_block_go) {
  ByteRing ring(limits(16384));
  std::deque<RingBytes> pieces;
  for (std::uint32_t whose = 0; whose < 5; ++whose) {
    pieces.push_back(ring.copy(bytes_of(3000, whose)));
  }
  pieces.push_back(ring.copy(bytes_of(3000, 5)));  // 18000 in flight: past 16384
  const ByteRing::Figures grown = ring.figures();
  FOC_CHECK(grown.blocks == 2 && grown.grown == 1 && grown.block >= 24576);
  for (std::uint32_t whose = 0; whose < 6; ++whose) {
    FOC_CHECK(holds(pieces[whose], 3000, whose));
  }
  const std::int64_t held = foc::own_heap::figures().bytes;
  for (int count = 0; count < 5; ++count) {
    pieces.pop_front();  // the old block's pieces
  }
  FOC_CHECK(held - foc::own_heap::figures().bytes >= 16384);  // the old block, freed
  FOC_CHECK(holds(pieces.front(), 3000, 5));
}

// Made smaller only after a calm - under a quarter of the block for 10 s - and back to
// twice what was in flight; a stream that swings less than that keeps its block.
FOC_TEST(byte_ring_made_smaller_after_a_calm) {
  ByteRing ring(limits(4096));
  const Clock::time_point start = Clock::now();
  std::deque<RingBytes> pieces;
  const auto flow = [&](std::size_t size, std::size_t in_flight, int from_s, int to_s) {
    for (int tenth = from_s * 10; tenth < to_s * 10; ++tenth) {
      pieces.push_back(ring.copy(bytes_of(size, 0), start + std::chrono::milliseconds(tenth * 100)));
      while (pieces.size() > in_flight) {
        pieces.pop_front();
      }
    }
  };
  flow(40000, 10, 0, 5);  // ~400 KB in flight
  const std::size_t heavy = ring.figures().block;
  FOC_CHECK(heavy >= 400000);
  flow(30000, 10, 5, 30);  // under a quarter? no: three quarters - kept
  FOC_CHECK(ring.figures().block == heavy && ring.figures().shrunk == 0);
  flow(4000, 10, 30, 35);  // under a quarter, but not for 10 s yet
  FOC_CHECK(ring.figures().block == heavy);
  flow(4000, 10, 35, 60);
  const ByteRing::Figures calm = ring.figures();
  FOC_CHECK(calm.shrunk == 1 && calm.block < heavy / 4 && calm.block >= std::size_t{2} * 40000);
}

// With `remember`: a picture busy, then quiet for minutes, then busy again keeps its one
// block (shrunk after the first quiet calm, it was grown again - its pages first-touched
// twice: the user's cast, 2026-12-06); quiet for longer than the span, it is made smaller
// all the same; and a block with nothing in it still goes after the calm.
FOC_TEST(byte_ring_remembers_its_peak_before_it_is_made_smaller) {
  ByteRing::Limits remembering = limits(4096);
  remembering.remember = seconds(300);
  ByteRing ring(remembering);
  const Clock::time_point start = Clock::now();
  std::deque<RingBytes> pieces;
  const auto flow = [&](std::size_t size, std::size_t in_flight, int from_s, int to_s) {
    for (int tenth = from_s * 10; tenth < to_s * 10; ++tenth) {
      pieces.push_back(ring.copy(bytes_of(size, 0), start + std::chrono::milliseconds(tenth * 100)));
      while (pieces.size() > in_flight) {
        pieces.pop_front();
      }
    }
  };
  flow(40000, 10, 0, 5);  // ~400 KB in flight (grown to it from the first block)
  const ByteRing::Figures busy = ring.figures();
  flow(4000, 10, 5, 185);  // three minutes quiet: under a quarter, but within the span
  FOC_CHECK(ring.figures().block == busy.block && ring.figures().shrunk == 0);
  flow(40000, 10, 185, 190);  // busy again: the same block, none made
  FOC_CHECK(ring.figures().blocks == busy.blocks && ring.figures().grown == busy.grown);
  flow(4000, 10, 190, 520);  // quiet for longer than the span: made smaller
  const ByteRing::Figures quiet = ring.figures();
  FOC_CHECK(quiet.shrunk == 1 && quiet.block < busy.block / 4);
  // Nothing in it and nothing expected: let go after a whole calm empty, the span
  // notwithstanding.
  pieces.clear();
  for (int second = 525; second <= 570; second += 5) {
    ring.tend(start + seconds(second));
  }
  FOC_CHECK(ring.figures().idled == 1 && ring.figures().block == 0);
}

// What a ring tells as its block changes (Limits::told; the pipeline's FrameRing trace
// event): each block made, grown, made smaller, let go idle or let go, with its sizes -
// after the ring's lock, so that whoever is told may ask the ring itself.
struct Told {
  std::array<int, 6> times{};  // by ByteRing::Change::What
  ByteRing::Change last;
  ByteRing* ring = nullptr;
  std::size_t block_seen = 0;  // the ring's block, asked from inside the hook
};
Told g_told;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): the hook has no context

int told(ByteRing::Change::What what) {
  return g_told.times.at(static_cast<std::size_t>(what));
}

FOC_TEST(byte_ring_tells_each_change_of_its_block) {
  using What = ByteRing::Change::What;
  g_told = {};
  ByteRing::Limits telling = limits(4096);
  telling.remember = seconds(300);
  telling.told = [](const ByteRing::Change& change) noexcept {
    ++g_told.times.at(static_cast<std::size_t>(change.what));
    g_told.last = change;
    if (g_told.ring != nullptr) {
      g_told.block_seen = g_told.ring->figures().block;  // (under the ring's lock: never returns)
    }
  };
  ByteRing ring(telling);
  g_told.ring = &ring;
  const Clock::time_point start = Clock::now();
  std::deque<RingBytes> pieces;
  const auto flow = [&](std::size_t size, std::size_t in_flight, int from_s, int to_s) {
    for (int tenth = from_s * 10; tenth < to_s * 10; ++tenth) {
      pieces.push_back(ring.copy(bytes_of(size, 0), start + std::chrono::milliseconds(tenth * 100)));
      while (pieces.size() > in_flight) {
        pieces.pop_front();
      }
    }
  };
  flow(40000, 10, 0, 5);  // ~400 KB in flight: made, then grown to it
  const ByteRing::Figures busy = ring.figures();
  FOC_CHECK(told(What::Made) == 1 && told(What::Grown) == static_cast<int>(busy.grown) && busy.grown > 0);
  FOC_CHECK(g_told.last.what == What::Grown && g_told.last.after == busy.block &&
            g_told.block_seen == busy.block);
  FOC_CHECK(g_told.last.before < g_told.last.after);
  flow(4000, 10, 5, 520);  // quiet for longer than the span: made smaller, once
  const ByteRing::Figures quiet = ring.figures();
  FOC_CHECK(told(What::Shrunk) == 1 && g_told.last.what == What::Shrunk);
  FOC_CHECK(g_told.last.before == busy.block && g_told.last.after == quiet.block &&
            g_told.block_seen == quiet.block);
  FOC_CHECK(g_told.last.peak * 4 < g_told.last.before);
  pieces.clear();
  for (int second = 525; second <= 570; second += 5) {
    ring.tend(start + seconds(second));
  }
  FOC_CHECK(told(What::Idled) == 1 && g_told.last.before == quiet.block && g_told.last.after == 0);
  pieces.push_back(ring.copy(bytes_of(4000, 0), start + seconds(600)));  // pieces again: a block made
  FOC_CHECK(told(What::Made) == 2 && g_told.last.before == 0 && g_told.last.after == ring.figures().block);
  pieces.clear();
  ring.let_go_all();
  FOC_CHECK(told(What::LetGo) == 1 && g_told.last.after == 0 && ring.figures().block == 0);
  ring.let_go_all();  // nothing to let go: nothing told
  FOC_CHECK(told(What::LetGo) == 1 && told(What::None) == 0);
  g_told.ring = nullptr;
}

// A picture held: no frames come, so the ring is tended; empty through a whole calm, its
// block is let go - and the next frames get a block like the one they had.
FOC_TEST(byte_ring_lets_an_idle_block_go) {
  ByteRing ring(limits(4096));
  const Clock::time_point start = Clock::now();
  std::deque<RingBytes> pieces;
  for (int count = 0; count < 30; ++count) {
    pieces.push_back(ring.copy(bytes_of(20000, 0), start));
    if (pieces.size() > 5) {
      pieces.pop_front();
    }
  }
  pieces.clear();
  const std::size_t had = ring.figures().block;
  ring.tend(start + seconds(5));
  ring.tend(start + seconds(11));  // ten seconds - but they began with the flow
  FOC_CHECK(ring.figures().block == had);
  const std::int64_t held = foc::own_heap::figures().bytes;
  ring.tend(start + seconds(21));  // a whole calm with nothing in flight
  FOC_CHECK(ring.figures().block == 0 && ring.figures().idled == 1);
  FOC_CHECK(held - static_cast<std::int64_t>(foc::own_heap::figures().bytes) >=
            static_cast<std::int64_t>(had));
  RingBytes again = ring.copy(bytes_of(20000, 3), start + seconds(30));
  FOC_CHECK(again.in_ring() && ring.figures().block >= std::size_t{2} * 100000);
}

// Too large for any block, or a block refused (a 32-bit process short of room in one
// piece): the piece gets memory of its own, right all the same, and the refusal is counted.
std::byte* refuse(std::size_t /*size*/) noexcept {
  return nullptr;
}
FOC_TEST(byte_ring_gives_memory_of_its_own_when_it_must) {
  ByteRing ring(limits(4096, 65536));
  RingBytes large = ring.copy(bytes_of(70000, 1));
  FOC_CHECK(!large.in_ring() && holds(large, 70000, 1) && ring.figures().own == 1);
  ByteRing::Limits refusing = limits(4096);
  refusing.allocate = refuse;
  ByteRing short_of_room(refusing);
  RingBytes refused = short_of_room.copy(bytes_of(5000, 2));
  const ByteRing::Figures figures = short_of_room.figures();
  FOC_CHECK(!refused.in_ring() && holds(refused, 5000, 2));
  FOC_CHECK(figures.own == 1 && figures.refused == 1 && figures.refused_size >= 7500 && figures.block == 0);
}

// A piece moved keeps its bytes and its place; two can be swapped; a moved-from piece
// is empty.
FOC_TEST(byte_ring_pieces_move) {
  ByteRing ring(limits(65536));
  RingBytes one = ring.copy(bytes_of(1000, 1));
  RingBytes two(std::move(one));
  // NOLINTBEGIN(bugprone-use-after-move,clang-analyzer-cplusplus.Move): moved from, on purpose
  FOC_CHECK(one.empty() && !one.in_ring() && holds(two, 1000, 1));
  // NOLINTEND(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
  RingBytes own(bytes_of(500, 2));
  own = std::move(two);
  FOC_CHECK(holds(own, 1000, 1) && own.in_ring());
  RingBytes kept(bytes_of(500, 3));
  RingBytes moved(std::move(kept));
  FOC_CHECK(holds(moved, 500, 3) && !moved.in_ring());
}

// The flow it is for, replayed: a stream whose frames grow a twelfth every second for a
// minute (a spectrogram filling a 2160p screen: 600 B to 70 KB), a keyframe a second
// eight times the rest, sent a fragment at a time. The ring makes a block for each step
// half as large again - a handful - where the pool of 0.0.78 made a buffer in every
// few frames (each a block the heap had given back: page faults).
FOC_TEST(byte_ring_follows_a_growing_stream_in_a_few_blocks) {
  constexpr std::size_t kFps = 60;
  ByteRing ring({.first = std::size_t{256} << 10U,
                 .most = std::size_t{64} << 20U,
                 .places = kFps * 10,
                 .calm = seconds(10)});
  using Pool = foc::BufferPool<std::byte>;
  Pool pool({.spares = (kFps * 3 / 2) + 4,
             .largest = 1U << 24U,
             .most_bytes = 8U << 20U,
             .idle_takes = std::uint64_t{kFps} * 3});
  std::deque<RingBytes> ring_flight;
  std::deque<std::vector<std::byte>> pool_flight;
  const std::vector<std::byte> source = bytes_of(1U << 20U, 0);
  double size = 600.0;
  const Clock::time_point start = Clock::now();
  for (std::size_t frame = 0; frame < kFps * 90; ++frame) {
    if (frame < kFps * 60) {
      size *= 1.0 + (1.0 / (12.0 * kFps));
    }
    const std::size_t bytes = static_cast<std::size_t>(frame % kFps == 0 ? size * 8 : size) +
                              ((frame * 7919U) % static_cast<std::size_t>((size / 4) + 1));
    const Clock::time_point now = start + std::chrono::milliseconds((frame * 1000) / kFps);
    ring_flight.push_back(ring.copy(std::span(source).first(bytes), now));
    std::vector<std::byte> buffer = pool.take(bytes);
    buffer.resize(bytes);
    pool_flight.push_back(std::move(buffer));
    if (frame % kFps == 6 && ring_flight.size() > kFps) {  // a fragment built, a little after its last frame
      while (ring_flight.size() > 7) {
        ring_flight.pop_front();
      }
      while (pool_flight.size() > 7) {
        pool.give(std::move(pool_flight.front()));
        pool_flight.pop_front();
      }
    }
  }
  const ByteRing::Figures figures = ring.figures();
  const Pool::Figures pooled = pool.figures();
  FOC_CHECK(figures.own == 0 && figures.blocks <= 12);
  FOC_CHECK(figures.blocks * 10 < pooled.made);
  FOC_CHECK(figures.block < std::size_t{16} << 20U);  // what it holds follows the stream
}

// The flow of a real session, told what comes: 25 Mbit/s at 60 fps, the frames in flight
// deepening from one second to nine over the first minute (the device's lead deepening).
// Grown step by step that made 11 blocks, 256 KB to 30 MB (75 MB committed, measured
// 2026-12-04); told the flow's bitrate over the seconds kept, the ring makes one block and
// asks nothing more of the heap - and once the flow stops, lets it go after a calm.
FOC_TEST(byte_ring_told_what_comes_makes_one_block) {
  constexpr std::size_t kFps = 60;
  constexpr std::size_t kFrame = 52000;  // ~25 Mbit/s
  constexpr std::size_t kSlots = kFps * 10;
  ByteRing ring({.first = std::size_t{256} << 10U,
                 .most = std::size_t{64} << 20U,
                 .places = kSlots,
                 .calm = seconds(10)});
  std::vector<RingBytes> flight(kSlots);  // (made once: the test asks nothing of the heap either)
  const std::vector<std::byte> source = bytes_of(kFrame, 0);
  const Clock::time_point start = Clock::now();
  ring.expect(kFrame * kFps * 9);  // the pipeline at its start: the bitrate set, over 8 s kept and a fragment
  std::uint64_t asked = 0;
  for (std::size_t frame = 0; frame < kFps * 90; ++frame) {
    const Clock::time_point now = start + std::chrono::milliseconds((frame * 1000) / kFps);
    if (frame % kFps == 0) {
      ring.expect(kFrame * kFps * 9);  // once a second, measured
      ring.tend(now);
    }
    flight.at(frame % kSlots) = ring.copy(source, now);
    const std::size_t deep = std::min<std::size_t>(1 + (frame / (kFps * 7)), 9) * kFps;
    if (frame >= deep) {
      flight.at((frame - deep) % kSlots).reset();  // sent
    }
    if (frame == 0) {
      asked = allocations();
    }
  }
  const ByteRing::Figures figures = ring.figures();
  FOC_CHECK(figures.own == 0 && figures.blocks == 1 && figures.grown == 0 && figures.shrunk == 0);
  FOC_CHECK_HEAP(allocations() == asked);  // after the first frame: nothing asked of the heap
  FOC_CHECK(figures.block >= figures.most_in_flight && figures.block <= std::size_t{40} << 20U);

  // The flow stops: nothing expected, nothing in flight - let go after a calm.
  for (RingBytes& piece : flight) {
    piece.reset();
  }
  ring.expect(0);
  for (int second = 91; second <= 125; second += 11) {  // (the first calm still remembers the flow)
    ring.tend(start + seconds(second));
  }
  FOC_CHECK(ring.figures().block == 0 && ring.figures().idled == 1);
}

// A picture filling the screen: frames from 600 B to 52 KB over the first 40 s, and the
// flow measured each second. Told at first what the bitrate set allows, the ring makes
// that block and keeps it through the rise - a minute's calm while frames flow - where
// shrunk after 10 s of small frames it was grown three times more (measured 2026-12-04).
FOC_TEST(byte_ring_a_rising_flow_keeps_its_first_block) {
  constexpr std::size_t kFps = 60;
  constexpr std::size_t kSlots = kFps * 10;
  constexpr std::size_t kDeep = kFps * 4;  // four seconds in flight
  ByteRing ring({.first = std::size_t{256} << 10U,
                 .most = std::size_t{64} << 20U,
                 .places = kSlots,
                 .calm = seconds(10),
                 .calm_flowing = seconds(60)});
  std::vector<RingBytes> flight(kSlots);
  const std::vector<std::byte> source = bytes_of(std::size_t{64} << 10U, 0);
  const Clock::time_point start = Clock::now();
  ring.expect(std::size_t{52000} * kFps * 9);  // the bitrate set, over the seconds kept
  double size = 600.0;
  for (std::size_t frame = 0; frame < kFps * 90; ++frame) {
    const Clock::time_point now = start + std::chrono::milliseconds((frame * 1000) / kFps);
    if (frame < kFps * 40) {
      size *= 1.0 + (1.0 / (9.0 * kFps));  // (to ~51 KB at 40 s)
    }
    if (frame % kFps == 0 && frame > 0) {
      ring.expect(static_cast<std::size_t>(size) * kFps * 4);  // measured: this second's rate over 4 s
      ring.tend(now);
    }
    flight.at(frame % kSlots) = ring.copy(std::span(source).first(static_cast<std::size_t>(size)), now);
    if (frame >= kDeep) {
      flight.at((frame - kDeep) % kSlots).reset();
    }
  }
  const ByteRing::Figures figures = ring.figures();
  FOC_CHECK(figures.own == 0 && figures.blocks == 1 && figures.shrunk == 0);
}

// Told what comes, the ring is not made smaller than that while the flow goes on, even
// with little in flight (the device's lead short for now): a block made again and again
// costs more than one kept.
FOC_TEST(byte_ring_not_made_smaller_than_the_flow_expects) {
  ByteRing ring(limits(4096));
  const Clock::time_point start = Clock::now();
  ring.expect(400000);
  std::deque<RingBytes> pieces;
  for (int tenth = 0; tenth < 300; ++tenth) {
    pieces.push_back(ring.copy(bytes_of(4000, 0), start + std::chrono::milliseconds(tenth * 100)));
    if (pieces.size() > 10) {
      pieces.pop_front();
    }
  }
  FOC_CHECK(ring.figures().blocks == 1 && ring.figures().shrunk == 0 && ring.figures().block >= 400000);
  ring.expect(0);  // the flow says nothing now: the calm rule as before
  for (int tenth = 300; tenth < 450; ++tenth) {
    pieces.push_back(ring.copy(bytes_of(4000, 0), start + std::chrono::milliseconds(tenth * 100)));
    if (pieces.size() > 10) {
      pieces.pop_front();
    }
  }
  FOC_CHECK(ring.figures().shrunk == 1 && ring.figures().block < 400000);
}

// Two threads, as in the player: the encoder's copies, the sender letting them go.
FOC_TEST(byte_ring_two_threads) {
  ByteRing ring(limits(1U << 16U));
  foc::Mutex mutex;
  std::deque<RingBytes> queue;
  std::atomic<bool> done{false};
  std::atomic<int> wrong{0};
  std::thread sender([&] {
    while (!done.load() || !queue.empty()) {
      RingBytes piece;
      {
        const foc::MutexLock lock(mutex);
        if (!queue.empty()) {
          piece = std::move(queue.front());
          queue.pop_front();
        }
      }
      if (!piece.empty()) {
        const auto whose = static_cast<std::uint32_t>(piece.size() % 251);
        wrong += holds(piece, piece.size(), whose) ? 0 : 1;
      }
    }
  });
  for (std::size_t count = 0; count < 20000; ++count) {
    const std::size_t size = 100 + ((count * 7919) % 9000);
    RingBytes piece = ring.copy(bytes_of(size, static_cast<std::uint32_t>(size % 251)));
    const foc::MutexLock lock(mutex);
    queue.push_back(std::move(piece));
  }
  done.store(true);
  sender.join();
  FOC_CHECK(wrong.load() == 0);
}

}  // namespace
