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

constexpr std::uint64_t kFullHdPixels = std::uint64_t{kFullHdWidth} * kFullHdHeight;
constexpr std::uint64_t kBytesPerMegabyte = 1'000'000;
constexpr std::uint64_t kBgraBytesPerPixel = 4;
constexpr std::uint64_t kNv12BytesPerTwoPixels = 3;  // a byte of brightness a pixel, half that again of colour

constexpr std::uint32_t kIntel = 0x8086;
constexpr std::uint32_t kNvidia = 0x10DE;
constexpr std::uint32_t kAmd = 0x1002;

[[nodiscard]] constexpr bool on_card(std::uint8_t place) noexcept {
  return place < kMostCards;
}

[[nodiscard]] bool valid(std::uint8_t place, const Inventory& inventory) noexcept {
  return place == kProcessor || place < std::min(inventory.card_count, kMostCards);
}

// A stage's cost, given at 1080p, for the picture's size.
[[nodiscard]] std::uint64_t scaled(std::uint32_t at_full_hd, const Inventory& inventory) noexcept {
  return (std::uint64_t{at_full_hd} * inventory.width * inventory.height) / kFullHdPixels;
}

// `bytes` from one place to another: down from a card, up to a card, or both.
[[nodiscard]] std::uint64_t crossing(std::uint8_t from, std::uint8_t to, std::uint64_t bytes,
                                     const Costs& costs) noexcept {
  if (from == to) {
    return 0;
  }
  std::uint64_t per_megabyte = 0;
  if (on_card(from)) {
    per_megabyte += costs.down_per_mb;
  }
  if (on_card(to)) {
    per_megabyte += costs.up_per_mb;
  }
  return (per_megabyte * bytes) / kBytesPerMegabyte;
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

// Measured 2026-12-04 (sandbox, the Spectrogram - drawing with GDI there: its canvas
// uploaded to the card, or handed over in memory - H.264 1080p60, Intel Iris Xe; each
// thread's cycles from fb2k-trace's census), per picture:
// - compose and convert on the card: the picture thread with the hardware encoder, 32 M
//   cycles a second - 530 thousand a picture for both (split 350 / 180: a guess);
// - convert on the processor: the picture thread with the software encoder, 185 M a second
//   less those 32 - 2,550 thousand (its timing: 0.8 ms a picture);
// - encode on a card: the encoder feed thread handing textures over, 96 M a second - 1,600;
// - encode on the processor: Microsoft's encoder's threads, 1,590 M a second, and the feed
//   handing pictures over, 123 M - 28,550;
// - copy: the visualizer copy handing its canvas over in memory (after a window read at the
//   first picture) against uploading what it painted, 340 against 133 M a second - 3,450
//   thousand for 8.3 MB: 415 a megabyte.
// Guesses until measured (staged in docs/video-backlog.md: the forced-route harness):
// down and up as the copy, 415 a megabyte (a painted canvas uploads only what changed: less);
// composing on the processor (not built) 3,000; waking a card 2,000 (its cost is power, not
// cycles: a stand-in).
const Costs& seed_costs() noexcept {
  static constexpr Costs kSeeds{.compose_on_card = 350,
                                .compose_on_processor = 3'000,
                                .convert_on_card = 180,
                                .convert_on_processor = 2'550,
                                .encode_on_card = 1'600,
                                .encode_on_processor = 28'550,
                                .down_per_mb = 415,
                                .up_per_mb = 415,
                                .copy_per_mb = 415,
                                .wake = 2'000};
  return kSeeds;
}

std::uint32_t cost_of(const Route& route, const Inventory& inventory, const Costs& costs) noexcept {
  const std::uint64_t pixels = std::uint64_t{inventory.width} * inventory.height;
  const std::uint64_t bgra = pixels * kBgraBytesPerPixel;
  const std::uint64_t nv12 = (pixels * kNv12BytesPerTwoPixels) / 2;
  const bool layout = route.compose != kNowhere;
  std::uint64_t total = 0;
  if (layout) {
    total += scaled(on_card(route.compose) ? costs.compose_on_card : costs.compose_on_processor, inventory);
  }
  total += scaled(on_card(route.convert) ? costs.convert_on_card : costs.convert_on_processor, inventory);
  total += scaled(on_card(route.encode) ? costs.encode_on_card : costs.encode_on_processor, inventory);
  const std::uint8_t first = layout ? route.compose : route.convert;
  total += crossing(route.draw, first, bgra, costs);
  if (route.draw == kProcessor && first == kProcessor) {
    total += (std::uint64_t{costs.copy_per_mb} * bgra) / kBytesPerMegabyte;
  }
  if (layout) {
    total += crossing(route.compose, route.convert, bgra, costs);
  }
  total += crossing(route.convert, route.encode, nv12, costs);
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
  return static_cast<std::uint32_t>(std::min<std::uint64_t>(total, std::numeric_limits<std::uint32_t>::max()));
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

// As of 2026-12-04 (video_pipeline.cpp start_host, start_layout, convert_picture): the
// layout and the card's conversion are made on the hardware encoder's device only, the two
// together. Without the layout, a picture on that card (drawn there, or a painted canvas
// uploaded there) is converted there, and any other in memory - on the processor, then
// uploaded as NV12. The software encoder takes pictures converted on the processor.
bool built(const Route& route, const Inventory& inventory) noexcept {
  if (!possible(route, inventory)) {
    return false;
  }
  if (route.compose != kNowhere) {
    return on_card(route.encode) && route.compose == route.encode && route.convert == route.encode;
  }
  if (on_card(route.encode)) {
    if (route.convert == route.encode) {
      return route.draw == route.encode || route.draw == kProcessor;
    }
    return route.convert == kProcessor;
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
  if (!encoder) {
    route.compose = kNowhere;  // the layout is lost (found 2026-12-04)
    route.convert = kProcessor;
    route.encode = kProcessor;
    return route;
  }
  route.encode = *encoder;
  if (inventory.layout) {
    route.compose = *encoder;
    route.convert = *encoder;
  } else {
    route.compose = kNowhere;
    route.convert = route.draw == *encoder || route.draw == kProcessor ? *encoder : kProcessor;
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
  if (built(route, inventory) && (!result.best || cost < result.best_cost)) {
    result.best = route;
    result.best_cost = cost;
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
  if (cheapest.route && (!result.best || cheapest.cost < result.best_cost) && !built(*cheapest.route, inventory)) {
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
