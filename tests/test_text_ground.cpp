// How much frost layout C's lines and badges need (core/video/layout/text_ground.h): one pixel's
// least dimming, an edge's help, the clutter a blur calms, and the choice of colors and frost over
// made-up grounds.
#include <Windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/video/layout/contrast.h"
#include "core/video/layout/text_ground.h"
#include "core/video/layout/text_look.h"
#include "testing.h"

namespace {

using foc::video::layout::blend;
using foc::video::layout::choose_ground;
using foc::video::layout::clutter;
using foc::video::layout::Contrast;
using foc::video::layout::contrast;
using foc::video::layout::contrast_aim;
using foc::video::layout::GroundAsk;
using foc::video::layout::GroundChoice;
using foc::video::layout::GroundPlanes;
using foc::video::layout::GroundScratch;
using foc::video::layout::kBadgePart;
using foc::video::layout::kCalmEnough;
using foc::video::layout::kFrostBlurs;
using foc::video::layout::kMostDim;
using foc::video::layout::kWhiteText;
using foc::video::layout::least_dim;
using foc::video::layout::luminance;
using foc::video::layout::PartFrost;
using foc::video::layout::PixelBox;
using foc::video::layout::TextColour;
using foc::video::layout::TextEdge;
using foc::video::layout::TextPart;

constexpr std::uint32_t kWidth = 160;
constexpr std::uint32_t kHeight = 60;
constexpr std::uint32_t kBlack = 0x000000;
constexpr std::uint32_t kWhite = 0xFFFFFF;
constexpr PixelBox kCard{.left = 20, .top = 15, .right = 140, .bottom = 45};

// A made-up block: grounds (one per blur step), the letters (bars across the card's middle) and no edge.
struct Block {
  std::array<std::vector<std::byte>, kFrostBlurs.size()> grounds;
  std::vector<std::uint8_t> letters = std::vector<std::uint8_t>(static_cast<std::size_t>(kWidth) * kHeight);
  std::vector<std::uint8_t> edge = std::vector<std::uint8_t>(static_cast<std::size_t>(kWidth) * kHeight);

  // Every step's ground one colour; or, with `busy`, the unblurred one a fine checkerboard of it and black.
  explicit Block(std::uint32_t colour, bool busy = false) {
    for (std::size_t step = 0; step < grounds.size(); ++step) {
      std::vector<std::byte>& ground = grounds.at(step);
      ground.resize(static_cast<std::size_t>(kWidth) * kHeight * 4);
      for (std::uint32_t row = 0; row < kHeight; ++row) {
        for (std::uint32_t column = 0; column < kWidth; ++column) {
          const bool dark = busy && step == 0 && ((row + column) % 2 == 0);
          const std::uint32_t here = dark ? kBlack : colour;
          const std::size_t at = ((static_cast<std::size_t>(row) * kWidth) + column) * 4;
          ground.at(at) = static_cast<std::byte>(here & 0xFFU);
          ground.at(at + 1) = static_cast<std::byte>((here >> 8U) & 0xFFU);
          ground.at(at + 2) = static_cast<std::byte>((here >> 16U) & 0xFFU);
          ground.at(at + 3) = std::byte{0xFF};
        }
      }
    }
    // Strokes: three-pixel bars, three apart, down the card's middle rows.
    for (std::uint32_t row = 25; row < 35; ++row) {
      for (std::uint32_t column = 30; column < 130; ++column) {
        if (column % 6 < 3) {
          letters.at((static_cast<std::size_t>(row) * kWidth) + column) = 0xFF;
        }
      }
    }
  }

  [[nodiscard]] GroundPlanes planes() const {
    GroundPlanes made{.grounds = {},
                      .letters = letters,
                      .edge = edge,
                      .width = kWidth,
                      .height = kHeight,
                      .ground_stride = kWidth * 4,
                      .alpha_stride = kWidth};
    for (std::size_t step = 0; step < grounds.size(); ++step) {
      made.grounds.at(step) = grounds.at(step);
    }
    return made;
  }
};

// The text's sizes (text_look.h): each element's own times the size for all of them; its share of
// its usual size sizes the rows and pills made for that one.
FOC_TEST(text_sizes_scale_each_element) {
  using foc::video::layout::TextElement;
  using foc::video::layout::TextSizes;
  const auto about = [](float one, float other) { return std::fabs(one - other) < 0.001F; };
  TextSizes sizes;
  FOC_CHECK(about(sizes.of(TextElement::Title), 50.0F) && about(sizes.share(TextElement::Title), 1.0F));
  FOC_CHECK(about(sizes.of(TextElement::Badges), 21.0F) && about(sizes.of(TextElement::Times), 24.0F));
  sizes.scale = 120;
  FOC_CHECK(about(sizes.of(TextElement::Title), 60.0F) && about(sizes.share(TextElement::Badges), 1.2F));
  sizes.sizes.at(static_cast<std::size_t>(TextElement::Badges)) = 28;
  FOC_CHECK(about(sizes.of(TextElement::Badges), 33.6F) && about(sizes.share(TextElement::Badges), 1.6F));
  FOC_CHECK(about(sizes.share(TextElement::Artist), 1.2F));  // (the others as they were)
}

// The least dimming makes the pixel read, and no less does; none over a ground that reads already.
FOC_TEST(text_ground_least_dim) {
  const double aim = contrast_aim(Contrast::Strong, false);
  const std::uint32_t text = kWhiteText.lines.at(3);
  FOC_CHECK(least_dim(kBlack, text, kBlack, kBlack, 0.0F, aim, kMostDim) == 0.0F);
  constexpr std::uint32_t kGray = 0x909090;
  const float dim = least_dim(kGray, text, kBlack, kBlack, 0.0F, aim, kMostDim);
  FOC_CHECK(dim > 0.0F && dim <= kMostDim);
  FOC_CHECK(contrast(luminance(text), luminance(blend(kGray, kBlack, static_cast<double>(dim) + 0.01))) >=
            aim);
  FOC_CHECK(contrast(luminance(text), luminance(blend(kGray, kBlack, static_cast<double>(dim) - 0.02))) <
            aim);
  // White text over white: past the frost's most.
  FOC_CHECK(least_dim(kWhite, text, kBlack, kBlack, 0.0F, aim, kMostDim) > kMostDim);
  // A dark edge over the pixel helps: less dimming.
  FOC_CHECK(least_dim(kGray, text, kBlack, kBlack, 0.5F, aim, kMostDim) < dim);
}

// Clutter: none over a flat ground, much over a checkerboard; the blurred steps of it calm.
FOC_TEST(text_ground_clutter) {
  GroundScratch scratch;
  const TextPart part{.card = kCard, .line = 1};
  const Block flat(0x808080);
  FOC_CHECK(clutter(flat.planes(), part, 0, scratch) < 0.01);
  const Block busy(0xFFFFFF, true);
  FOC_CHECK(clutter(busy.planes(), part, 0, scratch) > kCalmEnough);
  FOC_CHECK(clutter(busy.planes(), part, 1, scratch) < 0.01);
}

// Auto: black text over white, white over black, neither frosted; White over white falls short.
FOC_TEST(text_ground_auto_colours) {
  GroundScratch scratch;
  const std::array<TextPart, 2> parts{TextPart{.card = kCard, .line = 0}, TextPart{.card = kCard, .line = 3}};
  const Block white(kWhite);
  const GroundChoice over_white = choose_ground(white.planes(), parts, GroundAsk{}, scratch);
  FOC_CHECK(over_white.black);
  FOC_CHECK(over_white.short_count == 0);
  FOC_CHECK(over_white.parts.at(0).dim == 0.0F && over_white.parts.at(1).dim == 0.0F);
  const Block black(kBlack);
  const GroundChoice over_black = choose_ground(black.planes(), parts, GroundAsk{}, scratch);
  FOC_CHECK(!over_black.black);
  FOC_CHECK(over_black.short_count == 0 && over_black.change == 0.0);
  const GroundChoice forced =
      choose_ground(white.planes(), parts, GroundAsk{.colour = TextColour::White}, scratch);
  FOC_CHECK(!forced.black);
  // White on white: the title (3:1) reaches it dimmed; the small line (5:1) is past the most dimming.
  FOC_CHECK(forced.short_count == 1);
  FOC_CHECK(forced.parts.at(0).reaches && forced.parts.at(0).dim > 0.0F);
  FOC_CHECK(!(forced.parts.at(1).dim < kMostDim) && !forced.parts.at(1).reaches);
}

// Auto keeps the color shown for the same text over a near tie: a gray where white and black need
// about as much change picks one afresh, and keeps the other when that one is shown.
FOC_TEST(text_ground_auto_keeps_its_colour) {
  GroundScratch scratch;
  const std::array<TextPart, 2> parts{TextPart{.card = kCard, .line = 0}, TextPart{.card = kCard, .line = 3}};
  bool tied = false;
  for (std::uint32_t level = 0x50; level <= 0xB0 && !tied; level += 2) {
    const Block gray((level << 16U) | (level << 8U) | level);
    const GroundChoice white =
        choose_ground(gray.planes(), parts, GroundAsk{.colour = TextColour::White}, scratch);
    const GroundChoice black =
        choose_ground(gray.planes(), parts, GroundAsk{.colour = TextColour::Black}, scratch);
    if (white.short_count != black.short_count || white.change <= 0.0 || black.change <= 0.0) {
      continue;
    }
    const double ratio = white.change / black.change;
    if (ratio < 0.85 || ratio > 1.15) {
      continue;
    }
    tied = true;
    const GroundChoice fresh = choose_ground(gray.planes(), parts, GroundAsk{}, scratch);
    FOC_CHECK(fresh.black == (black.change < white.change));
    const TextColour other = fresh.black ? TextColour::White : TextColour::Black;
    const GroundChoice kept = choose_ground(gray.planes(), parts, GroundAsk{.showing = other}, scratch);
    FOC_CHECK(kept.black == (other == TextColour::Black));
  }
  FOC_CHECK(tied);
  // Over white, black is clearly better: shown white gives way.
  const Block white(kWhite);
  FOC_CHECK(choose_ground(white.planes(), parts, GroundAsk{.showing = TextColour::White}, scratch).black);
}

// A busy ground is blurred before it is dimmed; a mid gray one dimmed only, the title less.
FOC_TEST(text_ground_blur_then_dim) {
  GroundScratch scratch;
  const std::array<TextPart, 2> parts{TextPart{.card = kCard, .line = 0}, TextPart{.card = kCard, .line = 3}};
  const GroundAsk white{.colour = TextColour::White, .edge = TextEdge::None};
  const Block gray(0x909090);
  const GroundChoice plain = choose_ground(gray.planes(), parts, white, scratch);
  FOC_CHECK(plain.short_count == 0);
  FOC_CHECK(plain.parts.at(0).blur == 0 && plain.parts.at(1).blur == 0);
  FOC_CHECK(plain.parts.at(0).dim < plain.parts.at(1).dim);  // 3:1 for the title, 5:1 for the rest
  const Block busy(0x909090, true);
  const GroundChoice calmed = choose_ground(busy.planes(), parts, white, scratch);
  FOC_CHECK(calmed.parts.at(1).blur == 1);
  FOC_CHECK(calmed.change > plain.change);
}

// Off: nothing frosted; a badge has its fill, which falls short over white with white text.
FOC_TEST(text_ground_off) {
  GroundScratch scratch;
  const std::array<TextPart, 1> badge{TextPart{.card = kCard, .line = kBadgePart}};
  const GroundAsk off{.colour = TextColour::White, .frost = false};
  const Block white(kWhite);
  const GroundChoice over_white = choose_ground(white.planes(), badge, off, scratch);
  FOC_CHECK(over_white.short_count == 1 && over_white.parts.at(0).dim == 0.0F);
  const Block dark(0x303030);
  FOC_CHECK(choose_ground(dark.planes(), badge, off, scratch).short_count == 0);
}

// Planes a finding was weighed over, as dumped from TextLayer by hand: the ground's five cells
// stacked, the letters then the edge, and each part's card.
struct DumpedPlanes {
  std::vector<std::byte> grounds;
  std::vector<std::uint8_t> alphas;
  std::vector<TextPart> parts;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  bool read = false;
};

void read_header(std::ifstream& file, std::uint32_t& width, std::uint32_t& height) {
  std::string kind;
  int most = 0;
  file >> kind >> width >> height >> most;
  file.get();
}

// <stem>-ground.ppm, <stem>-alpha.pgm and <stem>-cards.txt (line, then the card's left top right bottom).
DumpedPlanes read_planes(const std::string& stem) {
  DumpedPlanes dumped;
  std::ifstream ground_file(stem + "-ground.ppm", std::ios::binary);
  std::ifstream alpha_file(stem + "-alpha.pgm", std::ios::binary);
  std::ifstream cards_file(stem + "-cards.txt");
  std::uint32_t stacked = 0;
  read_header(ground_file, dumped.width, stacked);
  dumped.height = stacked / static_cast<std::uint32_t>(kFrostBlurs.size());
  const std::size_t pixels = std::size_t{dumped.width} * stacked;
  std::vector<char> rgb(pixels * 3);
  ground_file.read(rgb.data(), static_cast<std::streamsize>(rgb.size()));
  dumped.grounds.resize(pixels * 4);
  for (std::size_t pixel = 0; pixel < pixels; ++pixel) {  // (blue first)
    dumped.grounds[(pixel * 4) + 0] = static_cast<std::byte>(rgb[(pixel * 3) + 2]);
    dumped.grounds[(pixel * 4) + 1] = static_cast<std::byte>(rgb[(pixel * 3) + 1]);
    dumped.grounds[(pixel * 4) + 2] = static_cast<std::byte>(rgb[pixel * 3]);
    dumped.grounds[(pixel * 4) + 3] = std::byte{0xFF};
  }
  std::uint32_t alpha_width = 0;
  std::uint32_t alpha_height = 0;
  read_header(alpha_file, alpha_width, alpha_height);
  std::vector<char> raw(std::size_t{alpha_width} * alpha_height);
  alpha_file.read(raw.data(), static_cast<std::streamsize>(raw.size()));
  dumped.alphas.resize(raw.size());
  std::ranges::transform(raw, dumped.alphas.begin(), [](char one) { return static_cast<std::uint8_t>(one); });
  int line = 0;
  std::array<double, 4> card{};
  while (cards_file >> line >> card[0] >> card[1] >> card[2] >> card[3]) {
    dumped.parts.push_back(TextPart{.card = PixelBox{.left = static_cast<int>(std::lround(card[0])),
                                                     .top = static_cast<int>(std::lround(card[1])),
                                                     .right = static_cast<int>(std::lround(card[2])),
                                                     .bottom = static_cast<int>(std::lround(card[3]))},
                                    .line = static_cast<std::uint8_t>(line)});
  }
  dumped.read =
      ground_file.good() && alpha_file.good() && !dumped.parts.empty() && alpha_width == dumped.width;
  return dumped;
}

std::string_view name_of(TextColour colour) {
  switch (colour) {
    case TextColour::Auto:
      return "Auto ";
    case TextColour::White:
      return "White";
    case TextColour::Black:
      return "Black";
  }
  return "?";
}

// One color's weighing, 15 times: its median and least time, and what it found.
void time_colour(const GroundPlanes& planes, std::span<const TextPart> parts, TextColour colour,
                 GroundScratch& scratch) {
  constexpr int kRounds = 15;
  std::vector<double> times;
  GroundChoice choice;
  for (int round = 0; round < kRounds; ++round) {
    const auto started = std::chrono::steady_clock::now();
    choice = choose_ground(planes, parts, GroundAsk{.colour = colour}, scratch);
    times.push_back(
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
  }
  std::ranges::sort(times);
  const auto frosted =
      std::ranges::count_if(std::span(choice.parts).first(parts.size()),
                            [](const PartFrost& part) { return part.blur > 0 || part.dim > 0.0F; });
  std::cout << "  " << name_of(colour) << ": " << times[times.size() / 2] << " ms (least " << times.front()
            << "), " << frosted << " of " << parts.size() << " frosted, "
            << (choice.black ? "black" : "white") << ", " << choice.short_count << " short\n";
}

// How long a finding's weighing takes over planes drawn by the cast (TextLayer's, kept by hand):
// FOC_GROUND_PLANES=<folder>\planes-N reads them (read_planes).
FOC_TEST(text_ground_weighing_time) {
  std::array<char, 512> base{};
  if (GetEnvironmentVariableA("FOC_GROUND_PLANES", base.data(), static_cast<DWORD>(base.size())) == 0) {
    std::cout << "  (run on request: FOC_GROUND_PLANES=<folder>\\planes-N)\n";
    return;
  }
  const DumpedPlanes dumped = read_planes(std::string(base.data()));
  FOC_CHECK(dumped.read);
  const std::size_t plane = std::size_t{dumped.width} * dumped.height;
  const std::size_t cell = plane * 4;
  GroundPlanes planes{.grounds = {},
                      .letters = std::span(dumped.alphas).first(plane),
                      .edge = std::span(dumped.alphas).subspan(plane, plane),
                      .width = dumped.width,
                      .height = dumped.height,
                      .ground_stride = dumped.width * 4,
                      .alpha_stride = dumped.width};
  for (std::size_t at = 0; at < kFrostBlurs.size(); ++at) {
    planes.grounds.at(at) = std::span<const std::byte>(dumped.grounds).subspan(cell * at, cell);
  }
  GroundScratch scratch;
  const std::vector<std::uint8_t> no_edge(plane, 0);
  for (const bool edge : {true, false}) {
    planes.edge = edge ? std::span(dumped.alphas).subspan(plane, plane) : std::span(no_edge);
    std::cout << (edge ? "  with its edge\n" : "  without an edge (the frost does it all)\n");
    for (const TextColour colour : {TextColour::Auto, TextColour::White, TextColour::Black}) {
      time_colour(planes, dumped.parts, colour, scratch);
    }
  }
}

}  // namespace
