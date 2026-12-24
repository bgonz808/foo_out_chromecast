// Which of the sizes a cover is kept decoded at serves a place wanting another (the user, 2026-12-23:
// "use existing as ready, update only as needed if different resolution copy is needed, something
// better than nothing"). One at least as large as wanted and at most a quarter larger serves as it is:
// drawn a little smaller, it looks the same (the flat covers posed are drawn with linear filtering and
// no smaller sizes - from twice the size they would shimmer). Otherwise the nearest kept one is shown
// at once, while the size wanted is decoded.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace foc::video::layout {

struct KeptSide {
  std::size_t index = 0;  // among the sizes given
  bool serves = false;    // as it is: nothing more to make
};

// `sides`: each kept size's side, in pixels (0: none kept there); `wanted`: the place's.
[[nodiscard]] constexpr std::optional<KeptSide> kept_side(std::span<const std::uint32_t> sides,
                                                          std::uint32_t wanted) noexcept {
  constexpr std::uint64_t kOver = 5;  // at most 5/4 of the size wanted
  constexpr std::uint64_t kOf = 4;
  const std::uint64_t want = wanted;
  std::optional<KeptSide> best;
  std::uint64_t best_side = 0;
  // How far a side is from the one wanted, as a ratio over and under: `one` nearer than `other`.
  const auto nearer = [want](std::uint64_t one, std::uint64_t other) {
    // one/want or want/one, against the same of other: compared by cross products.
    const std::uint64_t one_up = std::max(one, want);
    const std::uint64_t one_down = std::min(one, want);
    const std::uint64_t other_up = std::max(other, want);
    const std::uint64_t other_down = std::min(other, want);
    const std::uint64_t one_far = one_up * other_down;
    const std::uint64_t other_far = other_up * one_down;
    return one_far < other_far || (one_far == other_far && one > other);  // (a tie: the sharper)
  };
  for (std::size_t at = 0; at < sides.size(); ++at) {
    const std::uint64_t side = sides[at];
    if (side == 0) {
      continue;
    }
    const bool serves = side >= want && side * kOf <= want * kOver;
    // A size that serves beats one that does not; among those that serve, the smallest; else the
    // nearest.
    const bool better = !best || (serves && !best->serves) ||
                        (serves == best->serves && (serves ? side < best_side : nearer(side, best_side)));
    if (better) {
      best = KeptSide{.index = at, .serves = serves};
      best_side = side;
    }
  }
  return best;
}

}  // namespace foc::video::layout
