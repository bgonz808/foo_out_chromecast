#include "core/video/route/route_plan.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace foc::video::route {
namespace {

constexpr std::uint64_t kBytesPerMegabyte = 1'000'000;
constexpr double kPixelsPerMegapixel = 1'000'000.0;
// The sizes BySize is given at, in megapixels: 720p, 1080p, 1440p, 2160p (16:9).
constexpr std::array<double, 4> kSizeMegapixels{0.9216, 2.0736, 3.6864, 8.2944};
// A processor's cycles a second, for the budget (thousands): a typical 3 GHz.
constexpr std::uint64_t kThousandCyclesPerProcessor = 3'000'000;
constexpr std::uint64_t kPercent = 100;
constexpr std::uint64_t kBgraBytesPerPixel = 4;
constexpr std::uint64_t kNv12BytesPerTwoPixels =
    3;  // a byte of brightness a pixel, half that again of colour

constexpr std::uint32_t kIntel = 0x8086;
constexpr std::uint32_t kNvidia = 0x10DE;
constexpr std::uint32_t kAmd = 0x1002;

[[nodiscard]] constexpr bool on_card(std::uint8_t place) noexcept {
  return place < kMostCards;
}

[[nodiscard]] bool valid(std::uint8_t place, const Inventory& inventory) noexcept {
  return place == kProcessor || place < std::min(inventory.card_count, kMostCards);
}

[[nodiscard]] double megapixels(const Inventory& inventory) noexcept {
  return (static_cast<double>(inventory.width) * inventory.height) / kPixelsPerMegapixel;
}

// A stage on a card, at the picture's size.
[[nodiscard]] std::uint64_t at_size(const Line& line, const Inventory& inventory) noexcept {
  return line.fixed + static_cast<std::uint64_t>(line.per_megapixel * megapixels(inventory));
}

// A stage on the processor, at the picture's size: along the line through the two given
// sizes nearest it.
[[nodiscard]] std::uint64_t at_size(const BySize& sizes, const Inventory& inventory) noexcept {
  const double size = megapixels(inventory);
  std::size_t from = 0;
  while (from + 2 < kSizeMegapixels.size() && size > kSizeMegapixels.at(from + 1)) {
    ++from;
  }
  const double low = sizes.at.at(from);
  const double high = sizes.at.at(from + 1);
  const double share =
      (size - kSizeMegapixels.at(from)) / (kSizeMegapixels.at(from + 1) - kSizeMegapixels.at(from));
  return static_cast<std::uint64_t>(std::max(0.0, low + ((high - low) * share)));
}

// `bytes` from one place to another: down from a card, up to a card - by the card's
// memory - and from one card to another the drivers' waits besides.
[[nodiscard]] std::uint64_t crossing(std::uint8_t from, std::uint8_t to, std::uint64_t bytes,
                                     const Inventory& inventory, const Costs& costs) noexcept {
  if (from == to) {
    return 0;
  }
  std::uint64_t per_megabyte = 0;
  std::uint64_t fixed = 0;
  if (on_card(from)) {
    per_megabyte += inventory.cards.at(from).shared_memory ? costs.down_shared_per_mb : costs.down_own_per_mb;
  }
  if (on_card(to)) {
    per_megabyte += inventory.cards.at(to).shared_memory ? costs.up_shared_per_mb : costs.up_own_per_mb;
  }
  if (on_card(from) && on_card(to)) {
    fixed = costs.across_cards;
  }
  return fixed + ((per_megabyte * bytes) / kBytesPerMegabyte);
}

// Where the visualizer can draw.
[[nodiscard]] bool draws_there(std::uint8_t place, const Inventory& inventory) noexcept {
  switch (inventory.drawing) {
    case Drawing::OwnCard:
      return place == inventory.drawn_on && on_card(place);
    case Drawing::Processor:
      return place == kProcessor;
    case Drawing::Unknown:
    case Drawing::Movable:
      // On a card of ours to choose; with none, Direct2D draws on the processor (WARP).
      return inventory.card_count == 0 ? place == kProcessor : on_card(place);
  }
  return false;
}

[[nodiscard]] std::string_view vendor_name(std::uint32_t vendor) noexcept {
  switch (vendor) {
    case kIntel:
      return "Intel";
    case kNvidia:
      return "NVIDIA";
    case kAmd:
      return "AMD";
    default:
      return "card";
  }
}

[[nodiscard]] std::string name_of(std::uint8_t place, const Inventory& inventory) {
  if (!on_card(place)) {
    return "processor";
  }
  const std::uint32_t vendor = inventory.cards.at(place).vendor;
  const std::string name(vendor_name(vendor));
  std::size_t alike = 0;
  for (std::uint8_t card = 0; card < std::min(inventory.card_count, kMostCards); ++card) {
    alike += inventory.cards.at(card).vendor == vendor ? 1U : 0U;
  }
  return alike > 1 || name == "card" ? std::format("{} {}", name, place + 1) : name;
}

}  // namespace

// Measured 2026-12-05 (foc_perf.py routes, docs/measurements/route-costs-2026-12-05-*.tsv:
// the sandbox, no device, 60 pictures a second, every thread's cycles over 10 s; the laptop's
// Intel Iris Xe - memory shared - and RTX 4060 - its own), thousands of cycles a picture:
// - compose and convert on a card: the picture thread, 430 + 23 a megapixel (27-37 M cycles
//   a second from 720p to 2160p), split 300 / 130 (a guess: they are one thread's work);
// - encode on a card: the encoder feed, Media Foundation's and the driver's threads - Intel
//   1,350 + 600 + 900, NVIDIA 730 + 1,780: 2,700 + 60 a megapixel;
// - convert on the processor: the picture thread with the software encoder - 1,570, 2,980,
//   5,250, 17,250 at 720p, 1080p, 1440p, 2160p;
// - encode on the processor: Microsoft's encoder's threads and the feed - 13,490, 29,870,
//   60,840, 217,050 (2160p60: about five processors, and it kept up on this one's 20);
// - copy: a canvas handed over in memory against what it painted uploaded - 3,600 for 8.3 MB
//   (1080p), 1,470 for the layout's 4.6 MB: 400 a megabyte;
// - up: a canvas uploaded whole, 1,220 for 4.6 MB on Intel - 265 a megabyte; pictures in
//   memory to NVIDIA's encoder, about 4,200 for 3.1 MB - 1,350;
// - down: OpenGL read back against shared, Intel within the noise - 150 a megabyte (a
//   stand-in); NVIDIA 3,660 for 4.6 MB - 800;
// - across cards: projectM drawn on NVIDIA and encoded on Intel, 27,050 more than all on
//   NVIDIA, of which the bytes 4,900 by the above: 20,000 the drivers' waits.
// - draw: the visualizer copy's thread on a card's route - 1,630, 2,030, 2,730, 5,280 at
//   720p to 2160p (the Spectrogram: others differ - at runtime, measured): 1,100 + 500 a
//   megapixel;
// - canvas up: what a canvas painted, uploaded - inside the drawing above: 30 a megabyte;
// Guesses: composing on the processor (not built) as converting there; waking a card 2,000
// (its cost is power, not cycles: a stand-in); a route keeps up within half the processors.
const Costs& seed_costs() noexcept {
  static constexpr Costs kSeeds{.draw = Line{.fixed = 1'100, .per_megapixel = 500},
                                .compose_on_card = Line{.fixed = 300, .per_megapixel = 15},
                                .convert_on_card = Line{.fixed = 130, .per_megapixel = 8},
                                .encode_on_card = Line{.fixed = 2'700, .per_megapixel = 60},
                                .compose_on_processor = BySize{.at = {1'570, 2'980, 5'250, 17'250}},
                                .convert_on_processor = BySize{.at = {1'570, 2'980, 5'250, 17'250}},
                                .encode_on_processor = BySize{.at = {13'490, 29'870, 60'840, 217'050}},
                                .down_shared_per_mb = 150,
                                .down_own_per_mb = 800,
                                .up_shared_per_mb = 265,
                                .up_own_per_mb = 1'350,
                                .copy_per_mb = 400,
                                .canvas_up_per_mb = 30,
                                .across_cards = 20'000,
                                .wake = 2'000,
                                .budget_percent = 50};
  return kSeeds;
}

std::uint32_t cost_of(const Route& route, const Inventory& inventory, const Costs& costs) noexcept {
  const std::uint64_t pixels = std::uint64_t{inventory.width} * inventory.height;
  const std::uint64_t bgra = pixels * kBgraBytesPerPixel;
  const std::uint64_t nv12 = (pixels * kNv12BytesPerTwoPixels) / 2;
  const bool layout = route.compose != kNowhere;
  std::uint64_t total = at_size(costs.draw, inventory);
  if (layout) {
    total += on_card(route.compose) ? at_size(costs.compose_on_card, inventory)
                                    : at_size(costs.compose_on_processor, inventory);
  }
  total += on_card(route.convert) ? at_size(costs.convert_on_card, inventory)
                                  : at_size(costs.convert_on_processor, inventory);
  total += on_card(route.encode) ? at_size(costs.encode_on_card, inventory)
                                 : at_size(costs.encode_on_processor, inventory);
  const std::uint8_t first = layout ? route.compose : route.convert;
  if (route.draw == kProcessor) {
    // Drawn in memory: handed over there whole (copied), or what it painted uploaded.
    total += (std::uint64_t{on_card(first) ? costs.canvas_up_per_mb : costs.copy_per_mb} * bgra) /
             kBytesPerMegabyte;
  } else {
    total += crossing(route.draw, first, bgra, inventory, costs);
  }
  if (layout) {
    total += crossing(route.compose, route.convert, bgra, inventory, costs);
  }
  total += crossing(route.convert, route.encode, nv12, inventory, costs);
  // A card asleep is woken once, whatever runs on it - but not by us when the visualizer
  // draws there with its own device (it woke it).
  std::uint32_t woken = 0;
  const auto wake = [&](std::uint8_t place) {
    if (on_card(place) && place < inventory.card_count && inventory.cards.at(place).asleep) {
      woken |= 1U << place;
    }
  };
  if (inventory.drawing != Drawing::OwnCard) {
    wake(route.draw);
  }
  if (layout) {
    wake(route.compose);
  }
  wake(route.convert);
  wake(route.encode);
  for (std::uint8_t card = 0; card < kMostCards; ++card) {
    total += ((woken >> card) & 1U) != 0U ? costs.wake : 0U;
  }
  return static_cast<std::uint32_t>(
      std::min<std::uint64_t>(total, std::numeric_limits<std::uint32_t>::max()));
}

bool keeps_up(const Route& route, const Inventory& inventory, const Costs& costs) noexcept {
  const std::uint64_t asked = std::uint64_t{cost_of(route, inventory, costs)} * inventory.frames_per_second;
  const std::uint64_t allowed =
      (std::uint64_t{inventory.processors} * kThousandCyclesPerProcessor * costs.budget_percent) / kPercent;
  return asked <= allowed;
}

bool possible(const Route& route, const Inventory& inventory) noexcept {
  const bool layout = route.compose != kNowhere;
  if (layout != inventory.layout || (layout && !valid(route.compose, inventory)) ||
      !valid(route.draw, inventory) || !valid(route.convert, inventory) || !valid(route.encode, inventory) ||
      !draws_there(route.draw, inventory)) {
    return false;
  }
  return on_card(route.encode) ? inventory.cards.at(route.encode).encodes : inventory.software_encoder;
}

// As of 2026-12-05 (video_pipeline.cpp start_host, start_layout, convert_picture,
// give_picture): the layout and the card's conversion are made on one device, the two
// together - the hardware encoder's, or (the software encoder, step 3) one of ours on the
// first card, the NV12 picture read back. Without the layout, a picture on that card (drawn
// there, or a painted canvas uploaded there) is converted there, and any other in memory -
// on the processor (then, for a card's encoder, uploaded as NV12).
bool built(const Route& route, const Inventory& inventory) noexcept {
  if (!possible(route, inventory)) {
    return false;
  }
  // The card the picture is made on: the hardware encoder's, or ours (the first) for the
  // software encoder.
  const std::uint8_t card = on_card(route.encode) ? route.encode : std::uint8_t{0};
  if (route.compose != kNowhere) {
    return on_card(route.compose) && route.compose == card && route.convert == card;
  }
  if (route.convert == card && on_card(card)) {
    return route.draw == card || route.draw == kProcessor;
  }
  return route.convert == kProcessor;
}

std::optional<Route> today(const Inventory& inventory) noexcept {
  std::optional<std::uint8_t> encoder;
  for (std::uint8_t card = 0; card < std::min(inventory.card_count, kMostCards); ++card) {
    if (inventory.cards.at(card).encodes) {
      encoder = card;
      break;
    }
  }
  if (!encoder && !inventory.software_encoder) {
    return std::nullopt;
  }
  Route route;
  switch (inventory.drawing) {
    case Drawing::OwnCard:
      route.draw = inventory.drawn_on;
      break;
    case Drawing::Processor:
      route.draw = kProcessor;
      break;
    case Drawing::Unknown:
    case Drawing::Movable:
      // Direct2D draws on a texture of ours on the encoder's card; with no card's encoder,
      // on its own device: the first card's.
      if (encoder) {
        route.draw = *encoder;
      } else {
        route.draw = inventory.card_count > 0 ? std::uint8_t{0} : kProcessor;
      }
      break;
  }
  // The card the picture is made on: the encoder's, or (the software encoder, since step 3)
  // one of ours on the first card - none without a card (the layout is lost then).
  route.encode = encoder ? *encoder : kProcessor;
  std::uint8_t card = kProcessor;
  if (encoder) {
    card = *encoder;
  } else if (inventory.card_count > 0) {
    card = 0;
  }
  if (!on_card(card)) {
    route.compose = kNowhere;
    route.convert = kProcessor;
    return route;
  }
  if (inventory.layout) {
    route.compose = card;
    route.convert = card;
  } else {
    route.compose = kNowhere;
    route.convert = route.draw == card || route.draw == kProcessor ? card : kProcessor;
  }
  return route;
}

namespace {

// The cheapest route seen, of any kind.
struct Cheapest {
  std::optional<Route> route;
  std::uint32_t cost = 0;
};

// One route weighed into `result` (the cheapest built) and `cheapest` (of all).
void weigh(const Route& route, const Inventory& inventory, const Costs& costs, Plan& result,
           Cheapest& cheapest) noexcept {
  if (!possible(route, inventory)) {
    return;
  }
  ++result.weighed;
  const std::uint32_t cost = cost_of(route, inventory, costs);
  // Built: the cheapest that keeps up, and only without one the cheapest of all.
  if (built(route, inventory)) {
    const bool up = keeps_up(route, inventory, costs);
    const bool better = !result.best || (up && !result.best_keeps_up) ||
                        (up == result.best_keeps_up && cost < result.best_cost);
    if (better) {
      result.best = route;
      result.best_cost = cost;
      result.best_keeps_up = up;
    }
  }
  if (!cheapest.route || cost < cheapest.cost) {
    cheapest = Cheapest{.route = route, .cost = cost};
  }
}

}  // namespace

Plan plan(const Inventory& inventory, const Costs& costs) noexcept {
  // The places, cards first (in Windows' order), then the processor.
  std::array<std::uint8_t, kMostCards + 1> places{};
  std::size_t count = 0;
  for (std::uint8_t card = 0; card < std::min(inventory.card_count, kMostCards); ++card) {
    places.at(count++) = card;
  }
  places.at(count++) = kProcessor;
  const std::array<std::uint8_t, 1> no_layout{kNowhere};
  const std::size_t compose_count = inventory.layout ? count : no_layout.size();

  Plan result;
  Cheapest cheapest;
  for (std::size_t draw = 0; draw < count; ++draw) {
    for (std::size_t compose = 0; compose < compose_count; ++compose) {
      for (std::size_t convert = 0; convert < count; ++convert) {
        for (std::size_t encode = 0; encode < count; ++encode) {
          weigh(Route{.draw = places.at(draw),
                      .compose = inventory.layout ? places.at(compose) : no_layout.at(0),
                      .convert = places.at(convert),
                      .encode = places.at(encode)},
                inventory, costs, result, cheapest);
        }
      }
    }
  }
  if (cheapest.route && (!result.best || cheapest.cost < result.best_cost) &&
      !built(*cheapest.route, inventory)) {
    result.unbuilt = cheapest.route;
    result.unbuilt_cost = cheapest.cost;
  }
  return result;
}

std::string text(const Route& route, const Inventory& inventory) {
  std::string words = "draw " + name_of(route.draw, inventory);
  if (route.compose != kNowhere) {
    words += " > compose " + name_of(route.compose, inventory);
  }
  words += " > convert " + name_of(route.convert, inventory);
  words += " > encode " + name_of(route.encode, inventory);
  return words;
}

}  // namespace foc::video::route
