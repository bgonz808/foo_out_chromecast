// What there is to route the cast picture over, as found on this PC (route_plan.h): its
// graphics cards in Windows' order (the software renderer left out), which of them have a
// hardware encoder for the codec, and whether Windows' software encoder takes it. Where the
// visualizer draws (Inventory::drawing) is learned from its first picture; its host fills
// that in.
#pragma once

#include <cstdint>
#include <optional>

#include "core/video/codec.h"
#include "core/video/route/route_plan.h"

namespace foc::video::route {

// Lists the cards (under a millisecond) and their encoders (not starting any). The
// encoders are listed again only when the cards differ from the last time - a driver
// installed, a card added, enabled or gone - and remembered otherwise: listing them took
// 20-25 ms at every picture's start (2026-12-04).
struct Taken {
  Inventory inventory;
  bool encoders_listed = false;  // listed now (false: as remembered)
};
[[nodiscard]] Taken take_inventory(Codec codec, std::uint32_t width, std::uint32_t height,
                                   std::uint32_t frames_per_second, bool layout);

// Which of the inventory's cards has this id (video::card_id); kProcessor if none does.
[[nodiscard]] std::uint8_t card_index(const Inventory& inventory, std::uint64_t card) noexcept;

// The first card in Windows' order (the software renderer left out) - the inventory's card 0,
// where the cast composes when its encoder is not a card's - listed alone, its encoders not
// looked for. None if there is no card.
[[nodiscard]] std::optional<std::uint64_t> first_card();

}  // namespace foc::video::route
