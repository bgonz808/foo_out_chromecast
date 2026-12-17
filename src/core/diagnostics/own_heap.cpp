#include "own_heap.h"

#include <malloc.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>

#ifdef FOC_ALLOC_SITES
#include <Windows.h>

#include <array>
#include <cstdio>
#include <cwchar>
#endif

namespace foc::own_heap {
namespace {

#ifdef FOC_ALLOC_SITES
// Diagnostics build only: each allocation's call stack, counted while recording. A table
// with no allocation of its own (it is asked from inside operator new), under a spin lock.
constexpr std::size_t kDepth = 14;
constexpr std::size_t kSites = 16384;

struct Site {
  std::uint64_t count = 0;
  std::uint64_t bytes = 0;
  std::array<void*, kDepth> frames{};
  unsigned long hash = 0;
  unsigned short depth = 0;
};

struct Sites {
  std::atomic<bool> on{false};
  std::atomic_flag busy;
  std::atomic<std::int64_t> since{0};
  std::uint64_t lost = 0;
  std::array<Site, kSites> table{};
};

Sites& sites() noexcept {
  constinit static Sites kept;
  return kept;
}

void lock(Sites& all) noexcept {
  while (all.busy.test_and_set(std::memory_order_acquire)) {
    YieldProcessor();
  }
}

void note_site(std::size_t bytes) noexcept {
  Sites& all = sites();
  if (!all.on.load(std::memory_order_relaxed)) {
    return;
  }
  Site seen;
  seen.depth = RtlCaptureStackBackTrace(1, static_cast<DWORD>(kDepth), seen.frames.data(), &seen.hash);
  lock(all);
  std::size_t at = seen.hash % kSites;
  bool kept = false;
  for (std::size_t probe = 0; probe < kSites && !kept; ++probe, at = (at + 1) % kSites) {
    Site& site = all.table[at];
    if (site.count == 0) {
      site = seen;
    }
    if (site.hash == seen.hash && site.depth == seen.depth && site.frames == seen.frames) {
      ++site.count;
      site.bytes += bytes;
      kept = true;
    }
  }
  all.lost += kept ? 0 : 1;
  all.busy.clear(std::memory_order_release);
}
#endif

// Plain atomics, constant-initialised (operator new runs before any constructor of
// ours, from the first static object on).
struct Counters {
  std::atomic<std::int64_t> bytes{0};
  std::atomic<std::int64_t> blocks{0};
  std::atomic<std::uint64_t> allocations{0};
  std::atomic<std::uint64_t> requested{0};
};

Counters& counters() noexcept {
  constinit static Counters kept;
  return kept;
}

void took(std::size_t bytes) noexcept {
  Counters& now = counters();
  now.bytes.fetch_add(static_cast<std::int64_t>(bytes), std::memory_order_relaxed);
  now.blocks.fetch_add(1, std::memory_order_relaxed);
  now.allocations.fetch_add(1, std::memory_order_relaxed);
  now.requested.fetch_add(bytes, std::memory_order_relaxed);
#ifdef FOC_ALLOC_SITES
  note_site(bytes);
#endif
}

void gave(std::size_t bytes) noexcept {
  Counters& now = counters();
  now.bytes.fetch_sub(static_cast<std::int64_t>(bytes), std::memory_order_relaxed);
  now.blocks.fetch_sub(1, std::memory_order_relaxed);
}

// A block for operator new: from the C runtime's heap, counted. Nothing if there is none.
void* counted(std::size_t size) noexcept {
  // NOLINTNEXTLINE(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory): this is operator new
  void* block = std::malloc(size != 0 ? size : 1);
  if (block != nullptr) {
    took(_msize(block));
  }
  return block;
}

void* counted_aligned(std::size_t size, std::size_t alignment) noexcept {
  void* block = _aligned_malloc(size != 0 ? size : 1, alignment);
  if (block != nullptr) {
    took(_aligned_msize(block, alignment, 0));
  }
  return block;
}

void released(void* block) noexcept {
  if (block != nullptr) {
    gave(_msize(block));
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory): this is operator delete
    std::free(block);
  }
}

void released_aligned(void* block, std::size_t alignment) noexcept {
  if (block != nullptr) {
    gave(_aligned_msize(block, alignment, 0));
    _aligned_free(block);
  }
}

// As the standard says of operator new: on failure the new-handler is called, if there
// is one, and the block asked for again; with none, std::bad_alloc.
void* counted_or_throw(std::size_t size) {
  while (true) {
    if (void* block = counted(size); block != nullptr) {
      return block;
    }
    auto* const handler = std::get_new_handler();
    if (handler == nullptr) {
      throw std::bad_alloc();
    }
    handler();
  }
}

void* counted_aligned_or_throw(std::size_t size, std::size_t alignment) {
  while (true) {
    if (void* block = counted_aligned(size, alignment); block != nullptr) {
      return block;
    }
    auto* const handler = std::get_new_handler();
    if (handler == nullptr) {
      throw std::bad_alloc();
    }
    handler();
  }
}

}  // namespace

Figures figures() noexcept {
  const Counters& now = counters();
  return Figures{.bytes = now.bytes.load(std::memory_order_relaxed),
                 .blocks = now.blocks.load(std::memory_order_relaxed),
                 .allocations = now.allocations.load(std::memory_order_relaxed),
                 .requested = now.requested.load(std::memory_order_relaxed)};
}

#ifdef FOC_ALLOC_SITES
void record_sites(bool on) noexcept {
  Sites& all = sites();
  if (on) {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    all.since.store(now.QuadPart);
  }
  all.on.store(on);
}

bool write_sites(const wchar_t* path) noexcept {
  Sites& all = sites();
  all.on.store(false);
  lock(all);  // (a note under way has finished)
  all.busy.clear(std::memory_order_release);
  LARGE_INTEGER now{};
  LARGE_INTEGER rate{};
  QueryPerformanceCounter(&now);
  QueryPerformanceFrequency(&rate);
  FILE* file = nullptr;
  if (_wfopen_s(&file, path, L"w") != 0 || file == nullptr) {
    return false;
  }
  std::fprintf(file, "seconds %.3f lost %llu\n",
               static_cast<double>(now.QuadPart - all.since.load()) / static_cast<double>(rate.QuadPart),
               static_cast<unsigned long long>(all.lost));
  for (Site& site : all.table) {
    if (site.count == 0) {
      continue;
    }
    std::fprintf(file, "%llu %llu", static_cast<unsigned long long>(site.count),
                 static_cast<unsigned long long>(site.bytes));
    for (unsigned short i = 0; i < site.depth; ++i) {
      HMODULE module = nullptr;
      std::array<wchar_t, MAX_PATH> name{};
      if (GetModuleHandleExW(
              GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
              static_cast<LPCWSTR>(site.frames.at(i)), &module) != 0 &&
          module != nullptr) {
        GetModuleFileNameW(module, name.data(), MAX_PATH);
        const wchar_t* base = std::wcsrchr(name.data(), L'\\');
        std::fprintf(file, " %ls+0x%llx", base != nullptr ? base + 1 : name.data(),
                     static_cast<unsigned long long>(static_cast<const char*>(site.frames.at(i)) -
                                                     reinterpret_cast<const char*>(module)));
      } else {
        std::fprintf(file, " ?+%p", site.frames.at(i));
      }
    }
    std::fputc('\n', file);
    site = Site{};
  }
  all.lost = 0;
  std::fclose(file);
  return true;
}
#else
void record_sites(bool /*on*/) noexcept {}
bool write_sites(const wchar_t* /*path*/) noexcept {
  return false;
}
#endif

}  // namespace foc::own_heap

// The module's operator new and delete, every form: all memory our code asks of the C++
// runtime passes here (and only ours: the runtime is linked into this DLL).
// NOLINTBEGIN(misc-new-delete-overloads,readability-inconsistent-declaration-parameter-name,cert-dcl54-cpp,cppcoreguidelines-owning-memory)
void* operator new(std::size_t size) {
  return foc::own_heap::counted_or_throw(size);
}
void* operator new[](std::size_t size) {
  return foc::own_heap::counted_or_throw(size);
}
void* operator new(std::size_t size, const std::nothrow_t& /*unused*/) noexcept {
  return foc::own_heap::counted(size);
}
void* operator new[](std::size_t size, const std::nothrow_t& /*unused*/) noexcept {
  return foc::own_heap::counted(size);
}
void* operator new(std::size_t size, std::align_val_t alignment) {
  return foc::own_heap::counted_aligned_or_throw(size, static_cast<std::size_t>(alignment));
}
void* operator new[](std::size_t size, std::align_val_t alignment) {
  return foc::own_heap::counted_aligned_or_throw(size, static_cast<std::size_t>(alignment));
}
void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t& /*unused*/) noexcept {
  return foc::own_heap::counted_aligned(size, static_cast<std::size_t>(alignment));
}
void* operator new[](std::size_t size, std::align_val_t alignment,
                     const std::nothrow_t& /*unused*/) noexcept {
  return foc::own_heap::counted_aligned(size, static_cast<std::size_t>(alignment));
}
void operator delete(void* block) noexcept {
  foc::own_heap::released(block);
}
void operator delete[](void* block) noexcept {
  foc::own_heap::released(block);
}
void operator delete(void* block, std::size_t /*size*/) noexcept {
  foc::own_heap::released(block);
}
void operator delete[](void* block, std::size_t /*size*/) noexcept {
  foc::own_heap::released(block);
}
void operator delete(void* block, const std::nothrow_t& /*unused*/) noexcept {
  foc::own_heap::released(block);
}
void operator delete[](void* block, const std::nothrow_t& /*unused*/) noexcept {
  foc::own_heap::released(block);
}
void operator delete(void* block, std::align_val_t alignment) noexcept {
  foc::own_heap::released_aligned(block, static_cast<std::size_t>(alignment));
}
void operator delete[](void* block, std::align_val_t alignment) noexcept {
  foc::own_heap::released_aligned(block, static_cast<std::size_t>(alignment));
}
void operator delete(void* block, std::size_t /*size*/, std::align_val_t alignment) noexcept {
  foc::own_heap::released_aligned(block, static_cast<std::size_t>(alignment));
}
void operator delete[](void* block, std::size_t /*size*/, std::align_val_t alignment) noexcept {
  foc::own_heap::released_aligned(block, static_cast<std::size_t>(alignment));
}
void operator delete(void* block, std::align_val_t alignment, const std::nothrow_t& /*unused*/) noexcept {
  foc::own_heap::released_aligned(block, static_cast<std::size_t>(alignment));
}
void operator delete[](void* block, std::align_val_t alignment, const std::nothrow_t& /*unused*/) noexcept {
  foc::own_heap::released_aligned(block, static_cast<std::size_t>(alignment));
}
// NOLINTEND(misc-new-delete-overloads,readability-inconsistent-declaration-parameter-name,cert-dcl54-cpp,cppcoreguidelines-owning-memory)
