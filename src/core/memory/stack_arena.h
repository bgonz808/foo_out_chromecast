// Room on the stack for a function's working lists: std::pmr containers given its
// resource() take their memory from it, so a function called at every painting asks the
// heap for nothing. Lists that outgrow the room take the rest from the heap as usual
// (counted like any other allocation), and all of it is given back when the arena goes:
// it holds nothing past the call that made it. Nothing is freed inside it before then -
// size it for one call's lists.
#pragma once

#include <array>
#include <cstddef>
#include <memory_resource>

#include "core/attributes.h"

namespace foc {

template <std::size_t Bytes>
class StackArena {
 public:
  // (The room is only handed out, never read before it is written.)
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init,hicpp-member-init)
  StackArena() noexcept = default;
  ~StackArena() = default;
  StackArena(const StackArena&) = delete;
  StackArena& operator=(const StackArena&) = delete;
  StackArena(StackArena&&) = delete;
  StackArena& operator=(StackArena&&) = delete;

  [[nodiscard]] std::pmr::memory_resource* resource() noexcept FOC_LIFETIMEBOUND { return &resource_; }

 private:
  alignas(std::max_align_t) std::array<std::byte, Bytes> room_;
  std::pmr::monotonic_buffer_resource resource_{room_.data(), room_.size()};
};

}  // namespace foc
