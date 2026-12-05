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
using foc::video::route::keeps_up;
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

// A card with no encoder (step 3, 2026-12-05): the picture is made on the card all the same
// - the layout composed and the colours converted there - and read back as NV12 for the
// software encoder. Before, the layout was lost and the picture converted on the processor;
// the planner had named this route as the cheapest not built.
FOC_TEST(route_plan_keeps_the_layout_with_the_software_encoder) {
  const Inventory inventory = one_card(false);
  const Route made_on_the_card{.draw = 0, .compose = 0, .convert = 0, .encode = kProcessor};
  FOC_CHECK(today(inventory) == made_on_the_card);
  const Plan planned = plan(inventory, seed_costs());
  FOC_CHECK(planned.best == made_on_the_card);
  FOC_CHECK(!planned.unbuilt);
  const Route before{.draw = 0, .compose = kNowhere, .convert = kProcessor, .encode = kProcessor};
  Inventory no_layout = inventory;
  no_layout.layout = false;
  FOC_CHECK(planned.best_cost < cost_of(before, no_layout, seed_costs()));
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

// The cost follows the picture's size as measured: on a card mostly the same at every size,
// on the processor faster than the pixels.
FOC_TEST(route_plan_costs_follow_the_picture_size) {
  Inventory inventory = one_card(true);
  const Route software{.draw = 0, .compose = 0, .convert = 0, .encode = kProcessor};
  const std::uint32_t card_full_hd = cost_of(all_on(0), inventory, seed_costs());
  const std::uint32_t software_full_hd = cost_of(software, inventory, seed_costs());
  inventory.width = 3840;
  inventory.height = 2160;
  FOC_CHECK(cost_of(all_on(0), inventory, seed_costs()) < card_full_hd * 2);
  FOC_CHECK(cost_of(software, inventory, seed_costs()) > software_full_hd * 4);
}

// A picture crossing to or from a card with memory of its own costs more than one sharing
// the processor's; from one card to another, the drivers' waits besides.
FOC_TEST(route_plan_weighs_crossings_by_the_card) {
  Inventory inventory = laptop(Drawing::OwnCard, 1);
  inventory.cards.at(1).shared_memory = false;  // the NVIDIA card: its own memory
  const Route read_back_shared{.draw = 0, .compose = kNowhere, .convert = kProcessor, .encode = kProcessor};
  const Route read_back_own{.draw = 1, .compose = kNowhere, .convert = kProcessor, .encode = kProcessor};
  inventory.layout = false;
  FOC_CHECK(cost_of(read_back_own, inventory, seed_costs()) > cost_of(read_back_shared, inventory, seed_costs()));
  inventory.layout = true;
  const Route across{.draw = 1, .compose = 0, .convert = 0, .encode = 0};
  FOC_CHECK(cost_of(across, inventory, seed_costs()) >= cost_of(all_on(1), inventory, seed_costs()) +
                                                            seed_costs().across_cards);
}

// A route that would take more than its share of the processors does not keep up: the
// software encoder at 2160p60 on a four-processor PC. The planner takes one that does.
FOC_TEST(route_plan_prefers_a_route_that_keeps_up) {
  Inventory inventory = one_card(true);
  inventory.width = 3840;
  inventory.height = 2160;
  inventory.processors = 4;
  const Route software{.draw = 0, .compose = 0, .convert = 0, .encode = kProcessor};
  FOC_CHECK(!keeps_up(software, inventory, seed_costs()));
  FOC_CHECK(keeps_up(all_on(0), inventory, seed_costs()));
  const Plan planned = plan(inventory, seed_costs());
  FOC_CHECK(planned.best == all_on(0));
  FOC_CHECK(planned.best_keeps_up);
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
