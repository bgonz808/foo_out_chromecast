// What there is to route the cast picture over, as found on this PC (route_plan.h): its
// graphics cards in Windows' order (the software renderer left out), which of them have a
// hardware encoder for the codec, and whether Windows' software encoder takes it. Where the
// visualizer draws (Inventory::drawing) is learned from its first picture; its host fills
// that in.
#pragma once

#include <cstdint>

#include "core/video/codec.h"
#include "core/video/route/route_plan.h"

namespace foc::video::route {

// Lists the cards and the encoders (not starting any: milliseconds).
[[nodiscard]] Inventory take_inventory(Codec codec, std::uint32_t width, std::uint32_t height, bool layout);

// Which of the inventory's cards has this id (video::card_id); kProcessor if none does.
[[nodiscard]] std::uint8_t card_index(const Inventory& inventory, std::uint64_t card) noexcept;

}  // namespace foc::video::route
