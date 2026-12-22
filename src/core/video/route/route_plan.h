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
#include <string_view>

namespace foc::video::route {

inline constexpr std::uint8_t kMostCards = 4;
// A place that is no card: the processor. (And a stage that is not there: no layout.)
inline constexpr std::uint8_t kProcessor = 0xFF;
inline constexpr std::uint8_t kNowhere = 0xFE;
// The size the costs are given at.
inline constexpr std::uint32_t kFullHdWidth = 1920;
inline constexpr std::uint32_t kFullHdHeight = 1080;
inline constexpr std::uint32_t kUsualFramesPerSecond = 60;
inline constexpr std::uint32_t kUsualProcessors = 8;

// How the visualizer makes its pictures, as far as where they are made goes.
enum class Drawing : std::uint8_t {
  Unknown,    // not drawn yet: planned as Movable, and again at its first picture
  OwnCard,    // on its own device's card (a Direct3D swap chain, OpenGL): Inventory::drawn_on
  Movable,    // on a card of ours to choose (Direct2D: drawn on a texture of ours there)
  Processor,  // in memory (GDI, a window read): uploaded to a card from there
};

struct Card {
  std::uint64_t id = 0;       // video::card_id of its LUID
  std::uint32_t vendor = 0;   // its PCI vendor: 0x8086 Intel, 0x10DE NVIDIA, 0x1002 AMD
  bool encodes = false;       // it has a hardware encoder for the codec
  bool asleep = false;        // a laptop's second card, powered down: waking it costs
  bool shared_memory = true;  // the processor's memory (integrated) - or its own (discrete)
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
  std::uint32_t frames_per_second = kUsualFramesPerSecond;
  std::uint32_t processors = kUsualProcessors;  // logical processors, for whether a route keeps up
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

// A stage's cost on a card: a part the same at every size, and a part per megapixel - on a
// card most of a stage's work for us is the handing over, whatever the size (measured).
struct Line {
  std::uint32_t fixed = 0;
  std::uint32_t per_megapixel = 0;
};
// A stage's cost on the processor at 720p, 1080p, 1440p and 2160p (16:9); between and past
// them, along the line through the nearest two - it grows faster than the pixels (caches).
struct BySize {
  std::array<std::uint32_t, 4> at{};
};
// What a route costs, per picture: thousands of the processor's cycles - every thread's,
// ours, Media Foundation's and the graphics driver's: the processor is what foobar2000's own
// work competes for. Where each figure comes from is said where they are set (route_plan.cpp).
struct Costs {
  // The visualizer's own drawing and its picture being taken: the same on every route (it
  // does not change which is cheaper), but part of what a route asks of the processors.
  Line draw;
  Line compose_on_card;
  Line convert_on_card;
  Line encode_on_card;  // a hardware encoder handed a texture
  BySize compose_on_processor;
  BySize convert_on_processor;
  BySize encode_on_processor;  // the software encoder, its own threads included
  // A picture crossing, per megabyte: down from a card to memory, up from memory to a card -
  // a card sharing the processor's memory, or one with its own (across the bus: dearer).
  std::uint32_t down_shared_per_mb = 0;
  std::uint32_t down_own_per_mb = 0;
  std::uint32_t up_shared_per_mb = 0;
  std::uint32_t up_own_per_mb = 0;
  std::uint32_t copy_per_mb = 0;       // a picture drawn in memory handed over there (copied)
  std::uint32_t canvas_up_per_mb = 0;  // a picture drawn in memory to a card: what it painted, uploaded
  std::uint32_t across_cards = 0;      // a picture from one card to another: the drivers' waits
  std::uint32_t wake = 0;              // using a card that is asleep
  std::uint32_t budget_percent = 0;    // of the processors' time a route may take and keep up
};
// The costs measured so far (and the guesses still standing in for some).
[[nodiscard]] const Costs& seed_costs() noexcept;

// What `route` costs.
[[nodiscard]] std::uint32_t cost_of(const Route& route, const Inventory& inventory,
                                    const Costs& costs) noexcept;
// Whether the inventory allows `route`: an encoder where it encodes, the visualizer able to
// draw where it draws, the layout there when asked for.
[[nodiscard]] bool possible(const Route& route, const Inventory& inventory) noexcept;
// Whether our code takes `route` (as of this writing - kept with the code it describes).
[[nodiscard]] bool built(const Route& route, const Inventory& inventory) noexcept;
// Whether `route` keeps up: its pictures a second within the share of the processors the
// costs allow (Costs::budget_percent).
[[nodiscard]] bool keeps_up(const Route& route, const Inventory& inventory, const Costs& costs) noexcept;

// The route the pipeline takes without the planner (its rules before 2026-12-04): the
// first card with an encoder, else the software encoder; with that, the layout only when
// the encoder is a card's. Empty with no encoder at all.
[[nodiscard]] std::optional<Route> today(const Inventory& inventory) noexcept;

struct Plan {
  // The cheapest route our code takes that keeps up - or, none keeping up, the cheapest
  // (none at all: no built route keeps the layout).
  std::optional<Route> best;
  std::uint32_t best_cost = 0;
  bool best_keeps_up = true;
  std::optional<Route> unbuilt;  // the cheapest of all, when it is cheaper and not built
  std::uint32_t unbuilt_cost = 0;
  std::uint16_t weighed = 0;  // possible routes weighed
};
// Every possible route weighed. Ties go to the earlier card (Windows' order). Asks nothing
// of the heap.
[[nodiscard]] Plan plan(const Inventory& inventory, const Costs& costs) noexcept;

// A card's maker by its PCI vendor: "Intel", "NVIDIA", "AMD"; else "card".
[[nodiscard]] std::string_view vendor_name(std::uint32_t vendor) noexcept;

// For the log: "draw Intel > compose Intel > convert Intel > encode Intel".
[[nodiscard]] std::string text(const Route& route, const Inventory& inventory);

}  // namespace foc::video::route
