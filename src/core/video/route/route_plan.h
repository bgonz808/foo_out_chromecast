// The cast picture's route: where each stage of making it runs - on one of the PC's
// graphics cards or on the processor - weighed by what it costs (the user, 2026-12-04:
// "certain paths make sense on a GPU other paths make sense on CPU"; "A cost aware path
// solver could resolve the wiring for us").
//
// The stages, in order: the visualizer draws (where is given - or, for one drawing with
// Direct2D, ours to choose), the layout is composed around its picture, the picture is
// converted to NV12, and it is encoded. Between two places a picture crosses: down from a
// card to memory, up from memory to a card, or from one card to another (down and up:
// Direct3D 11 shares no textures between cards). Every route is weighed, those our code
// cannot take yet too (built()), so that the cheapest not yet built is known as well as
// the cheapest that is.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace foc::video::route {

inline constexpr std::uint8_t kMostCards = 4;
// A place that is no card: the processor. (And a stage that is not there: no layout.)
inline constexpr std::uint8_t kProcessor = 0xFF;
inline constexpr std::uint8_t kNowhere = 0xFE;
// The size the costs are given at.
inline constexpr std::uint32_t kFullHdWidth = 1920;
inline constexpr std::uint32_t kFullHdHeight = 1080;

// How the visualizer makes its pictures, as far as where they are made goes.
enum class Drawing : std::uint8_t {
  Unknown,    // not drawn yet: planned as Movable, and again at its first picture
  OwnCard,    // on its own device's card (a Direct3D swap chain, OpenGL): Inventory::drawn_on
  Movable,    // on a card of ours to choose (Direct2D: drawn on a texture of ours there)
  Processor,  // in memory (GDI, a window read): uploaded to a card from there
};

struct Card {
  std::uint64_t id = 0;      // video::card_id of its LUID
  std::uint32_t vendor = 0;  // its PCI vendor: 0x8086 Intel, 0x10DE NVIDIA, 0x1002 AMD
  bool encodes = false;      // it has a hardware encoder for the codec
  bool asleep = false;       // a laptop's second card, powered down: waking it costs
};

// What there is to route over.
struct Inventory {
  std::array<Card, kMostCards> cards{};  // in Windows' order (the first drives the screen)
  std::uint8_t card_count = 0;
  bool software_encoder = false;  // one for the codec (Windows' own: H.264 only)
  Drawing drawing = Drawing::Unknown;
  std::uint8_t drawn_on = kProcessor;  // Drawing::OwnCard: which card
  bool layout = true;                  // cover, title and progress around the visualizer
  std::uint32_t width = kFullHdWidth;
  std::uint32_t height = kFullHdHeight;
};

// Where each stage runs: an index into Inventory::cards, or kProcessor. Encoding on a
// card is its hardware encoder; on the processor, the software one.
struct Route {
  std::uint8_t draw = kProcessor;
  std::uint8_t compose = kNowhere;  // kNowhere: no layout
  std::uint8_t convert = kProcessor;
  std::uint8_t encode = kProcessor;
  friend bool operator==(const Route&, const Route&) = default;
};

// What a route costs, per picture: thousands of the processor's cycles at 1080p (scaled by
// the picture's pixels) - the processor is what foobar2000's own work competes for. Where
// each figure comes from is said where they are set (route_plan.cpp).
struct Costs {
  std::uint32_t compose_on_card = 0;
  std::uint32_t compose_on_processor = 0;
  std::uint32_t convert_on_card = 0;
  std::uint32_t convert_on_processor = 0;
  std::uint32_t encode_on_card = 0;       // a hardware encoder handed a texture
  std::uint32_t encode_on_processor = 0;  // the software encoder, its own threads included
  std::uint32_t down_per_mb = 0;          // a card to memory, per megabyte
  std::uint32_t up_per_mb = 0;            // memory to a card, per megabyte
  std::uint32_t copy_per_mb = 0;          // a picture drawn in memory handed over there (copied), per megabyte
  std::uint32_t wake = 0;                 // using a card that is asleep
};
// The costs measured so far (and the guesses still standing in for some).
[[nodiscard]] const Costs& seed_costs() noexcept;

// What `route` costs.
[[nodiscard]] std::uint32_t cost_of(const Route& route, const Inventory& inventory, const Costs& costs) noexcept;
// Whether the inventory allows `route`: an encoder where it encodes, the visualizer able to
// draw where it draws, the layout there when asked for.
[[nodiscard]] bool possible(const Route& route, const Inventory& inventory) noexcept;
// Whether our code takes `route` (as of this writing - kept with the code it describes).
[[nodiscard]] bool built(const Route& route, const Inventory& inventory) noexcept;

// The route the pipeline takes without the planner (its rules before 2026-12-04): the
// first card with an encoder, else the software encoder; with that, the layout only when
// the encoder is a card's. Empty with no encoder at all.
[[nodiscard]] std::optional<Route> today(const Inventory& inventory) noexcept;

struct Plan {
  std::optional<Route> best;  // the cheapest route our code takes (none: no built route keeps the layout)
  std::uint32_t best_cost = 0;
  std::optional<Route> unbuilt;  // the cheapest of all, when it is cheaper and not built
  std::uint32_t unbuilt_cost = 0;
  std::uint16_t weighed = 0;  // possible routes weighed
};
// Every possible route weighed. Ties go to the earlier card (Windows' order). Asks nothing
// of the heap.
[[nodiscard]] Plan plan(const Inventory& inventory, const Costs& costs) noexcept;

// For the log: "draw Intel > compose Intel > convert Intel > encode Intel".
[[nodiscard]] std::string text(const Route& route, const Inventory& inventory);

}  // namespace foc::video::route
