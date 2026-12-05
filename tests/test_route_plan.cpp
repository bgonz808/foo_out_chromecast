// The picture's route planner (core/video/route/route_plan.h): made-up inventories, each a
// case the user named (2026-12-04): an encoder on the visualizer's card, on another card,
// none on a card, no card at all - and a sleeping card left asleep.
#include <cstdint>
#include <optional>

#include "core/diagnostics/own_heap.h"
#include "core/video/route/route_plan.h"
#include "testing.h"

namespace {

using foc::video::route::Card;
using foc::video::route::cost_of;
using foc::video::route::Drawing;
using foc::video::route::Inventory;
using foc::video::route::kNowhere;
using foc::video::route::kProcessor;
using foc::video::route::Plan;
using foc::video::route::plan;
using foc::video::route::Route;
using foc::video::route::seed_costs;
using foc::video::route::today;

constexpr std::uint32_t kIntel = 0x8086;
constexpr std::uint32_t kNvidia = 0x10DE;

// The user's laptop: Intel Iris Xe (it drives the screen: first) and an RTX 4060, each
// with an encoder.
Inventory laptop(Drawing drawing, std::uint8_t drawn_on = kProcessor) {
  Inventory inventory;
  inventory.cards.at(0) = Card{.id = 1, .vendor = kIntel, .encodes = true};
  inventory.cards.at(1) = Card{.id = 2, .vendor = kNvidia, .encodes = true};
  inventory.card_count = 2;
  inventory.software_encoder = true;
  inventory.drawing = drawing;
  inventory.drawn_on = drawn_on;
  return inventory;
}

// One card, with or without an encoder.
Inventory one_card(bool encodes) {
  Inventory inventory;
  inventory.cards.at(0) = Card{.id = 1, .vendor = kIntel, .encodes = encodes};
  inventory.card_count = 1;
  inventory.software_encoder = true;
  inventory.drawing = Drawing::Movable;
  return inventory;
}

Route all_on(std::uint8_t place) {
  return Route{.draw = place, .compose = place, .convert = place, .encode = place};
}

// One card with an encoder: everything stays on it, as today.
FOC_TEST(route_plan_keeps_everything_on_one_card) {
  const Inventory inventory = one_card(true);
  const Plan planned = plan(inventory, seed_costs());
  FOC_CHECK(planned.best == all_on(0));
  FOC_CHECK(today(inventory) == all_on(0));
  FOC_CHECK(!planned.unbuilt);
}

// A visualizer drawing with its own device on the second card: today's encoder is the
// first card's, so every picture crosses (8.3 MB down and up); the planner encodes on the
// visualizer's card - a route already built.
FOC_TEST(route_plan_encodes_on_the_visualizers_card) {
  const Inventory inventory = laptop(Drawing::OwnCard, 1);
  const std::optional<Route> now = today(inventory);
  FOC_CHECK(now == (Route{.draw = 1, .compose = 0, .convert = 0, .encode = 0}));
  const Plan planned = plan(inventory, seed_costs());
  FOC_CHECK(planned.best == all_on(1));
  FOC_CHECK(now && planned.best_cost < cost_of(*now, inventory, seed_costs()));
  FOC_CHECK(!planned.unbuilt);
}

// A visualizer whose card is ours to choose (Direct2D), not yet drawn: the first card.
FOC_TEST(route_plan_prefers_the_first_card_when_free_to_choose) {
  for (const Drawing drawing : {Drawing::Movable, Drawing::Unknown}) {
    const Inventory inventory = laptop(drawing);
    FOC_CHECK(plan(inventory, seed_costs()).best == all_on(0));
    FOC_CHECK(today(inventory) == all_on(0));
  }
}

// A card with no encoder: today the layout is lost (the software encoder, the picture read
// back whole and converted on the processor). No built route keeps the layout; the
// cheapest not built composes and converts on the card and reads NV12 back - cheaper than
// today's even with the layout.
FOC_TEST(route_plan_finds_the_layout_lost_without_an_encoder) {
  const Inventory inventory = one_card(false);
  const std::optional<Route> now = today(inventory);
  FOC_CHECK(now == (Route{.draw = 0, .compose = kNowhere, .convert = kProcessor, .encode = kProcessor}));
  const Plan planned = plan(inventory, seed_costs());
  FOC_CHECK(!planned.best);
  FOC_CHECK(planned.unbuilt == (Route{.draw = 0, .compose = 0, .convert = 0, .encode = kProcessor}));
  FOC_CHECK(now && planned.unbuilt_cost < cost_of(*now, inventory, seed_costs()));
}

// No card at all: everything on the processor. Without the layout that is built (today's);
// with it, composing on the processor is not built yet.
FOC_TEST(route_plan_without_a_card_works_on_the_processor) {
  Inventory inventory;
  inventory.software_encoder = true;
  inventory.drawing = Drawing::Processor;
  inventory.layout = false;
  const Route processor{.draw = kProcessor, .compose = kNowhere, .convert = kProcessor, .encode = kProcessor};
  FOC_CHECK(today(inventory) == processor);
  FOC_CHECK(plan(inventory, seed_costs()).best == processor);
  inventory.layout = true;
  const Plan planned = plan(inventory, seed_costs());
  FOC_CHECK(!planned.best);
  FOC_CHECK(planned.unbuilt == all_on(kProcessor));
  inventory.software_encoder = false;
  FOC_CHECK(!today(inventory));
  FOC_CHECK(plan(inventory, seed_costs()).weighed == 0);
}

// A laptop's second card asleep: not woken for a visualizer that can draw anywhere - but
// used when the visualizer draws there itself (it woke it).
FOC_TEST(route_plan_leaves_a_sleeping_card_asleep) {
  Inventory inventory = laptop(Drawing::Movable);
  inventory.cards.at(0).encodes = false;  // the encoder only on the sleeping card ...
  inventory.cards.at(1).asleep = true;
  const Plan woken = plan(inventory, seed_costs());
  FOC_CHECK(woken.best == all_on(1));  // ... is still cheaper than the software encoder
  inventory.cards.at(0).encodes = true;
  FOC_CHECK(plan(inventory, seed_costs()).best == all_on(0));
  inventory.drawing = Drawing::OwnCard;
  inventory.drawn_on = 1;
  FOC_CHECK(plan(inventory, seed_costs()).best == all_on(1));
}

// The cost follows the picture's size.
FOC_TEST(route_plan_costs_follow_the_picture_size) {
  Inventory inventory = one_card(true);
  const std::uint32_t full_hd = cost_of(all_on(0), inventory, seed_costs());
  inventory.width = 3840;
  inventory.height = 2160;
  const std::uint32_t ultra_hd = cost_of(all_on(0), inventory, seed_costs());
  FOC_CHECK(ultra_hd == full_hd * 4);
}

// Planning asks nothing of the heap (it runs again at a visualizer's first picture).
FOC_TEST(route_plan_asks_nothing_of_the_heap) {
  const Inventory inventory = laptop(Drawing::OwnCard, 1);
  const std::uint64_t before = foc::own_heap::figures().allocations;
  std::uint32_t weighed = 0;
  for (int round = 0; round < 10; ++round) {
    weighed += plan(inventory, seed_costs()).weighed;
  }
  FOC_CHECK_HEAP(foc::own_heap::figures().allocations - before == 0);
  FOC_CHECK(weighed > 0);
}

}  // namespace
