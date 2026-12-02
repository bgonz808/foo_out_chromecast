#include "own_heap.h"

#include <malloc.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>

namespace foc::own_heap {
namespace {

// Plain atomics, constant-initialised (operator new runs before any constructor of
// ours, from the first static object on).
struct Counters {
  std::atomic<std::int64_t> bytes{0};
  std::atomic<std::int64_t> blocks{0};
  std::atomic<std::uint64_t> allocations{0};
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
                 .allocations = now.allocations.load(std::memory_order_relaxed)};
}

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
void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t& /*unused*/) noexcept {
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
