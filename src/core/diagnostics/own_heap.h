// What this component's own code holds on the heap, counted where it asks.
//
// Windows knows what a process holds, not who in it asked: a block of memory has no
// owner. foobar2000 with its library and a dozen components is gigabytes (the user's,
// ordinarily four to five), and a figure of the whole says nothing of us - not what we
// cost, not whether we leak. But the C++ runtime is linked into our DLL, so every
// `new` of our code - ours, the standard library's as we use it, the SDK's helpers
// compiled into us - passes operator new of this module and no other's. Replaced here
// with a counting one (own_heap.cpp), that is an exact figure: bytes and blocks held
// now, and how many were ever asked for (the pace of asking is what makes page faults
// and cache misses while a picture is made).
//
// Not in it: what others set aside on our behalf - the encoder's and Direct3D's own
// memory, a driver's, Media Foundation's samples. Those are read as steps in the
// process's figure around our parts' set-up and letting go.
//
// The cost: two additions an allocation and two a free, and the size asked of the heap
// at each (it knows it; nothing is stored beside the block).
#pragma once

#include <cstdint>

namespace foc::own_heap {

struct Figures {
  std::int64_t bytes = 0;         // held now (as the heap rounds a block up)
  std::int64_t blocks = 0;        // held now
  std::uint64_t allocations = 0;  // ever asked for, since the DLL was loaded
  std::uint64_t requested = 0;    // their bytes, in all (room asked for: not memory touched or moved)
};

// As it is at this moment. Any thread.
[[nodiscard]] Figures figures() noexcept;

// Where the allocations come from - only in a build made with FOC_ALLOC_SITES (never
// released; elsewhere both do nothing). From record_sites(true) on, each allocation's
// call stack is counted; write_sites stops that and writes one line a stack: count,
// bytes, then each frame as module+offset (tools/soak/alloc_sites.py names them from
// the PDB). Any thread.
void record_sites(bool on) noexcept;
bool write_sites(const wchar_t* path) noexcept;

}  // namespace foc::own_heap
