#include "core/video/layout/text_ground.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

#include "core/video/layout/contrast.h"
#include "core/video/layout/text_look.h"

namespace foc::video::layout {
namespace {

constexpr int kTouching = 2;        // the pixels within this of a part's letters are what it is read against
constexpr int kNear = 4;            // and within this, where its clutter is measured
constexpr std::uint8_t kSome = 13;  // a pixel with this much of a letter (5%) is the letter's
constexpr int kDetailReach = 10;    // the lightness measured this far past the card (its blur's reach)
// The fine detail of the lightness: what a Gaussian of sigma 3 takes away; the Gaussian as three box
// blurs (their half widths: 2, 2, 3 - W. Wells' sizes for sigma 3).
constexpr std::array<int, 3> kDetailBoxes{2, 2, 3};
constexpr double kDetailScale = 100.0;
constexpr double kShareRead = 0.9;  // a part reads when nine tenths of what touches its letters do
// Halvings of the dimming looked for: 0.6 / 2^8, finer than a step of 8-bit color (the frost's).
constexpr int kDimSteps = 8;
constexpr float kBlurChange = 0.15F;  // a blur alone changes the picture this much, as dimming goes
constexpr float kShort = 1.0e9F;      // a pixel no dimming within the limit helps
constexpr double kSwitch = 0.75;      // the color shown gives way to one needing a quarter less change

constexpr unsigned kRedShift = 16;
constexpr unsigned kGreenShift = 8;
constexpr std::uint32_t kChannel = 0xFF;
constexpr double kRed = 0.2126;
constexpr double kGreen = 0.7152;
constexpr double kBlue = 0.0722;
constexpr float kChannelMost = 255.0F;

struct Rgb {
  float red = 0.0F;
  float green = 0.0F;
  float blue = 0.0F;
};

constexpr Rgb rgb_of(std::uint32_t colour) noexcept {
  return Rgb{.red = static_cast<float>((colour >> kRedShift) & kChannel),
             .green = static_cast<float>((colour >> kGreenShift) & kChannel),
             .blue = static_cast<float>(colour & kChannel)};
}

// sRGB values (0-255, in quarters) as linear light: looked up, the pixels are many.
constexpr std::size_t kQuarters = 4;
constexpr std::size_t kLinearSteps = (255 * kQuarters) + 2;
const std::array<float, kLinearSteps>& linear_quarters() noexcept {
  static const std::array<float, kLinearSteps> table = [] {
    std::array<float, kLinearSteps> made{};
    for (std::size_t step = 0; step < made.size(); ++step) {
      const double value =
          std::min(1.0, static_cast<double>(step) / (kQuarters * static_cast<double>(kChannelMost)));
      made.at(step) = static_cast<float>(linear_light(value));
    }
    return made;
  }();
  return table;
}

float linear_of(float value) noexcept {
  const float at = std::clamp(value, 0.0F, kChannelMost) * static_cast<float>(kQuarters);
  const auto below = static_cast<std::size_t>(at);
  const float share = at - static_cast<float>(below);
  const std::array<float, kLinearSteps>& table = linear_quarters();
  return table.at(below) + ((table.at(below + 1) - table.at(below)) * share);
}

float luminance_of(const Rgb& colour) noexcept {
  return (static_cast<float>(kRed) * linear_of(colour.red)) +
         (static_cast<float>(kGreen) * linear_of(colour.green)) +
         (static_cast<float>(kBlue) * linear_of(colour.blue));
}

// A whole pixel's luminance: each channel's share looked up (exactly linear_of's at whole values).
float pixel_luminance(std::uint8_t red, std::uint8_t green, std::uint8_t blue) noexcept {
  using Table = std::array<float, 256>;
  static const std::array<Table, 3> tables = [] {
    std::array<Table, 3> made{};
    const std::array<double, 3> weights{kRed, kGreen, kBlue};
    for (std::size_t channel = 0; channel < made.size(); ++channel) {
      for (std::size_t value = 0; value < made.at(channel).size(); ++value) {
        made.at(channel).at(value) =
            static_cast<float>(weights.at(channel)) * linear_of(static_cast<float>(value));
      }
    }
    return made;
  }();
  // (Spans: a channel's whole value indexes its table, which has a place for each.)
  const std::span<const float, 256> reds(tables[0]);
  const std::span<const float, 256> greens(tables[1]);
  const std::span<const float, 256> blues(tables[2]);
  return reds[red] + greens[green] + blues[blue];
}

// Lightness as the cube root of luminance (Oklab's L for grays), looked up.
constexpr std::size_t kRootSteps = 4096;
float lightness_of(float luminance) noexcept {
  static const std::array<float, kRootSteps + 1> table = [] {
    std::array<float, kRootSteps + 1> made{};
    for (std::size_t step = 0; step < made.size(); ++step) {
      made.at(step) = static_cast<float>(std::cbrt(static_cast<double>(step) / kRootSteps));
    }
    return made;
  }();
  const float at = std::clamp(luminance, 0.0F, 1.0F) * static_cast<float>(kRootSteps);
  const auto below = std::min(static_cast<std::size_t>(at), kRootSteps - 1);
  const float share = at - static_cast<float>(below);
  return table.at(below) + ((table.at(below + 1) - table.at(below)) * share);
}

Rgb pixel_at(std::span<const std::byte> ground, std::uint32_t stride, int column, int row) noexcept {
  constexpr std::size_t kBytes = 4;
  const std::size_t at =
      (static_cast<std::size_t>(row) * stride) + (static_cast<std::size_t>(column) * kBytes);
  // Blue first; premultiplied and opaque, so as they are.
  return Rgb{.red = static_cast<float>(std::to_integer<std::uint8_t>(ground[at + 2])),
             .green = static_cast<float>(std::to_integer<std::uint8_t>(ground[at + 1])),
             .blue = static_cast<float>(std::to_integer<std::uint8_t>(ground[at]))};
}

// One colour's pass of a part's finding: its text, the frost's tint, the edge's color and strength.
struct Reading {
  float text_luminance = 0.0F;
  Rgb tint;
  Rgb edge;
  float edge_strength = 1.0F;
  double aim = kReadable;
  // The ground's luminance that reads: at most `darkest` or at least `lightest` (bounded()).
  float darkest = 0.0F;
  float lightest = 1.0F;
};

// contrast(text, ground) >= aim, as bounds on the ground's luminance: darker than the text by the
// aim, or lighter (worked out once; the pixels are many).
Reading bounded(Reading reading) noexcept {
  constexpr double kFlare = 0.05;  // contrast.h's
  const double text = static_cast<double>(reading.text_luminance) + kFlare;
  reading.darkest = static_cast<float>((text / reading.aim) - kFlare);
  reading.lightest = static_cast<float>((text * reading.aim) - kFlare);
  return reading;
}

bool reads(const Reading& reading, const Rgb& ground, float edge_alpha, float dim) noexcept {
  const auto mixed = [&](float under, float tint, float edge) {
    const float frosted = (under * (1.0F - dim)) + (tint * dim);
    return (frosted * (1.0F - edge_alpha)) + (edge * edge_alpha);
  };
  const Rgb out{.red = mixed(ground.red, reading.tint.red, reading.edge.red),
                .green = mixed(ground.green, reading.tint.green, reading.edge.green),
                .blue = mixed(ground.blue, reading.tint.blue, reading.edge.blue)};
  const float under = luminance_of(out);
  return under <= reading.darkest || under >= reading.lightest;
}

// The least dimming that makes one pixel read; kShort past `most`.
float pixel_dim(const Reading& reading, const Rgb& ground, float edge_alpha, float most) noexcept {
  if (reads(reading, ground, edge_alpha, 0.0F)) {
    return 0.0F;
  }
  if (!reads(reading, ground, edge_alpha, most)) {
    return kShort;
  }
  float low = 0.0F;
  float high = most;
  for (int step = 0; step < kDimSteps; ++step) {
    const float middle = (low + high) / 2.0F;
    (reads(reading, ground, edge_alpha, middle) ? high : low) = middle;
  }
  return high;
}

// A plane grown by `reach` each way (the most of the square around each pixel), rows then columns:
// each line the most of itself and its neighbours moved by 1 to `reach` either way, whole lines at
// a time (plain loops over bytes, which the compiler makes vector code of).
void grow(std::span<const std::uint8_t> from, std::span<std::uint8_t> passing, std::span<std::uint8_t> into,
          int width, int height, int reach) noexcept {
  const auto columns = static_cast<std::size_t>(width);
  const auto rows = static_cast<std::size_t>(height);
  const auto steps = static_cast<std::size_t>(std::max(reach, 0));
  const auto most_of = [](std::span<std::uint8_t> line, std::span<const std::uint8_t> other) {
    for (std::size_t at = 0; at < line.size(); ++at) {
      line[at] = std::max(line[at], other[at]);
    }
  };
  for (std::size_t row = 0; row < rows; ++row) {
    const std::span<const std::uint8_t> source = from.subspan(row * columns, columns);
    const std::span<std::uint8_t> line = passing.subspan(row * columns, columns);
    std::ranges::copy(source, line.begin());
    for (std::size_t step = 1; step <= steps && step < columns; ++step) {
      most_of(line.subspan(step), source.first(columns - step));  // from the left
      most_of(line.first(columns - step), source.subspan(step));  // from the right
    }
  }
  for (std::size_t row = 0; row < rows; ++row) {
    const std::span<std::uint8_t> line = into.subspan(row * columns, columns);
    std::ranges::copy(passing.subspan(row * columns, columns), line.begin());
    for (std::size_t step = 1; step <= steps; ++step) {
      if (row >= step) {
        most_of(line, passing.subspan((row - step) * columns, columns));
      }
      if (row + step < rows) {
        most_of(line, passing.subspan((row + step) * columns, columns));
      }
    }
  }
}

// A box blur of half width `reach`, edges held: along each row a running sum; then along the
// columns a whole row at a time, each row's sums from the row above's (contiguous: vector code).
void box_blur(std::span<float> plane, std::span<float> work, int width, int height, int reach) noexcept {
  const auto columns = static_cast<std::size_t>(width);
  const std::size_t pixels = columns * static_cast<std::size_t>(height);
  const float share = 1.0F / static_cast<float>((2 * reach) + 1);
  const auto held = [](int at, int length) {
    return static_cast<std::size_t>(std::clamp(at, 0, length - 1));
  };
  for (int row = 0; row < height; ++row) {
    const std::span<const float> line = plane.subspan(static_cast<std::size_t>(row) * columns, columns);
    const std::span<float> out = work.subspan(static_cast<std::size_t>(row) * columns, columns);
    float sum = 0.0F;
    for (int along = -reach; along <= reach; ++along) {
      sum += line[held(along, width)];
    }
    for (int along = 0; along < width; ++along) {
      out[static_cast<std::size_t>(along)] = sum * share;
      sum += line[held(along + reach + 1, width)] - line[held(along - reach, width)];
    }
  }
  const auto row_of = [&](std::span<float> of, int row) {
    return of.subspan(held(row, height) * columns, columns);
  };
  const std::span<float> first = plane.first(columns);
  std::ranges::fill(first, 0.0F);
  for (int row = -reach; row <= reach; ++row) {
    std::ranges::transform(first, row_of(work, row), first.begin(), std::plus<>());
  }
  for (int row = 1; row < height; ++row) {
    const std::span<float> here = plane.subspan(static_cast<std::size_t>(row) * columns, columns);
    std::ranges::transform(plane.subspan(static_cast<std::size_t>(row - 1) * columns, columns),
                           row_of(work, row + reach), here.begin(), std::plus<>());
    std::ranges::transform(here, row_of(work, row - reach - 1), here.begin(), std::minus<>());
  }
  std::ranges::transform(plane.first(pixels), plane.begin(), [share](float sum) { return sum * share; });
}

PixelBox clipped(const PixelBox& box, std::uint32_t width, std::uint32_t height) noexcept {
  return PixelBox{.left = std::clamp(box.left, 0, static_cast<int>(width)),
                  .top = std::clamp(box.top, 0, static_cast<int>(height)),
                  .right = std::clamp(box.right, 0, static_cast<int>(width)),
                  .bottom = std::clamp(box.bottom, 0, static_cast<int>(height))};
}

// A part's letters in its card, and what touches them and is near them.
struct Shape {
  PixelBox card;
  int width = 0;
  int height = 0;
};

Shape shape_of(const GroundPlanes& planes, const TextPart& part, GroundScratch& scratch) {
  Shape shape{.card = clipped(part.card, planes.width, planes.height)};
  shape.width = std::max(0, shape.card.right - shape.card.left);
  shape.height = std::max(0, shape.card.bottom - shape.card.top);
  const std::size_t pixels = static_cast<std::size_t>(shape.width) * static_cast<std::size_t>(shape.height);
  if (pixels == 0) {
    return shape;
  }
  for (int row = 0; row < shape.height; ++row) {
    const std::size_t from = (static_cast<std::size_t>(shape.card.top + row) * planes.alpha_stride) +
                             static_cast<std::size_t>(shape.card.left);
    std::copy_n(planes.letters.begin() + static_cast<std::ptrdiff_t>(from), shape.width,
                scratch.coverage.begin() + static_cast<std::ptrdiff_t>(row) * shape.width);
  }
  grow(scratch.coverage, scratch.passing, scratch.touching, shape.width, shape.height, kTouching);
  grow(scratch.coverage, scratch.passing, scratch.nearby, shape.width, shape.height, kNear);
  return shape;
}

// The dimming a part needs over the ground blurred by `blur`: the worst tenth of what touches its
// letters (kShort when that is past `most`).
float part_dim(const GroundPlanes& planes, const Shape& shape, const Reading& reading, std::size_t blur,
               float most, GroundScratch& scratch) {
  std::size_t count = 0;
  for (int row = 0; row < shape.height; ++row) {
    for (int column = 0; column < shape.width; ++column) {
      const std::size_t here = (static_cast<std::size_t>(row) * static_cast<std::size_t>(shape.width)) +
                               static_cast<std::size_t>(column);
      if (scratch.coverage[here] >= kSome || scratch.touching[here] < kSome) {
        continue;
      }
      const int across = shape.card.left + column;
      const int down = shape.card.top + row;
      const float edge =
          static_cast<float>(planes.edge[(static_cast<std::size_t>(down) * planes.alpha_stride) +
                                         static_cast<std::size_t>(across)]) /
          kChannelMost * reading.edge_strength;
      scratch.dims[count++] =
          pixel_dim(reading, pixel_at(planes.grounds.at(blur), planes.ground_stride, across, down),
                    std::min(edge, 1.0F), most);
    }
  }
  if (count == 0) {
    return 0.0F;
  }
  const auto worst = static_cast<std::ptrdiff_t>(std::ceil(kShareRead * static_cast<double>(count))) - 1;
  const auto nth =
      scratch.dims.begin() + std::clamp<std::ptrdiff_t>(worst, 0, static_cast<std::ptrdiff_t>(count) - 1);
  std::nth_element(scratch.dims.begin(), nth, scratch.dims.begin() + static_cast<std::ptrdiff_t>(count));
  return *nth;
}

// The fine detail of the lightness near a part's letters over the ground blurred by `blur` (x100).
double detail_of(const GroundPlanes& planes, const Shape& shape, std::size_t blur, GroundScratch& scratch) {
  const PixelBox window = clipped(PixelBox{.left = shape.card.left - kDetailReach,
                                           .top = shape.card.top - kDetailReach,
                                           .right = shape.card.right + kDetailReach,
                                           .bottom = shape.card.bottom + kDetailReach},
                                  planes.width, planes.height);
  const int width = window.right - window.left;
  const int height = window.bottom - window.top;
  const std::size_t pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  const std::span<float> light(scratch.lightness.data(), pixels);
  constexpr std::size_t kBytes = 4;
  for (int row = 0; row < height; ++row) {
    const std::span<const std::byte> line =
        planes.grounds.at(blur).subspan((static_cast<std::size_t>(window.top + row) * planes.ground_stride) +
                                            (static_cast<std::size_t>(window.left) * kBytes),
                                        static_cast<std::size_t>(width) * kBytes);
    const std::span<float> out = light.subspan(
        static_cast<std::size_t>(row) * static_cast<std::size_t>(width), static_cast<std::size_t>(width));
    for (std::size_t column = 0; column < out.size(); ++column) {
      // (Blue first.)
      out[column] = lightness_of(pixel_luminance(std::to_integer<std::uint8_t>(line[(column * kBytes) + 2]),
                                                 std::to_integer<std::uint8_t>(line[(column * kBytes) + 1]),
                                                 std::to_integer<std::uint8_t>(line[column * kBytes])));
    }
  }
  const std::span<float> work(scratch.work);
  const std::span<float> soft = work.subspan(pixels, pixels);
  const std::span<float> passes = work.first(pixels);
  std::ranges::copy(light, soft.begin());
  for (const int reach : kDetailBoxes) {
    box_blur(soft, passes, width, height, reach);
  }
  double sum = 0.0;
  std::size_t count = 0;
  for (int row = 0; row < shape.height; ++row) {
    for (int column = 0; column < shape.width; ++column) {
      if (scratch.nearby[(static_cast<std::size_t>(row) * static_cast<std::size_t>(shape.width)) +
                         static_cast<std::size_t>(column)] < kSome) {
        continue;
      }
      const std::size_t at =
          (static_cast<std::size_t>(shape.card.top + row - window.top) * static_cast<std::size_t>(width)) +
          static_cast<std::size_t>(shape.card.left + column - window.left);
      const auto fine = static_cast<double>(light[at] - soft[at]);
      sum += fine * fine;
      ++count;
    }
  }
  return count == 0 ? 0.0 : std::sqrt(sum / static_cast<double>(count)) * kDetailScale;
}

// The least blur step that calms what is near a part's letters (the last when none does).
std::uint8_t calming_blur(const GroundPlanes& planes, const Shape& shape, GroundScratch& scratch) {
  for (std::size_t step = 0; step + 1 < kFrostBlurs.size(); ++step) {
    if (detail_of(planes, shape, step, scratch) <= kCalmEnough) {
      return static_cast<std::uint8_t>(step);
    }
  }
  return static_cast<std::uint8_t>(kFrostBlurs.size() - 1);
}

// The blur step each part's ground needs, found once for both colors (its detail is the ground's own).
struct KnownBlurs {
  std::array<std::uint8_t, kMostParts> steps{};
  std::array<bool, kMostParts> known{};
};

// A part's frost (part `at`): none where it reads as it is; else the least blur that calms its ground,
// and the dimming that then reads (up to `most`).
PartFrost part_frost(const GroundPlanes& planes, const Shape& shape, const Reading& reading, float most,
                     std::size_t at, KnownBlurs& blurs, GroundScratch& scratch) {
  PartFrost frost;
  if (part_dim(planes, shape, reading, 0, most, scratch) <= 0.0F) {
    return frost;
  }
  if (!blurs.known.at(at)) {
    blurs.steps.at(at) = calming_blur(planes, shape, scratch);
    blurs.known.at(at) = true;
  }
  frost.blur = blurs.steps.at(at);
  const float dim = part_dim(planes, shape, reading, frost.blur, most, scratch);
  frost.reaches = dim <= most;
  frost.dim = std::min(dim, most);
  return frost;
}

// Each part's frost for text of `colours` (the frost off: whether it reads as it is).
GroundChoice choose_for(const GroundPlanes& planes, std::span<const TextPart> parts, const GroundAsk& ask,
                        const TextColours& colours, KnownBlurs& blurs, GroundScratch& scratch) {
  GroundChoice choice{.black = &colours == &kBlackText};
  for (std::size_t at = 0; at < parts.size(); ++at) {
    const TextPart& part = parts[at];
    const bool badge = part.line == kBadgePart;
    const Shape shape = shape_of(planes, part, scratch);
    const std::uint32_t text =
        badge ? colours.badge : colours.lines.at(std::min<std::size_t>(part.line, kTextLines - 1));
    Reading reading = bounded(Reading{.text_luminance = static_cast<float>(luminance(text)),
                                      .tint = rgb_of(colours.tint),
                                      .edge = rgb_of(colours.edge),
                                      .edge_strength = colours.edge_strength,
                                      .aim = contrast_aim(ask.contrast, part.line == 0)});
    PartFrost& frost = choice.parts.at(at);
    if (ask.frost) {
      frost = part_frost(planes, shape, reading, badge ? kMostBadgeDim : kMostDim, at, blurs, scratch);
      const double area = static_cast<double>(shape.width) * static_cast<double>(shape.height);
      choice.change += area * static_cast<double>(frost.dim + (frost.blur > 0 ? kBlurChange : 0.0F));
    } else {
      // Off: a badge keeps its fill (kBadgeFill), a line nothing.
      if (badge) {
        reading.tint = rgb_of(colours.badge_fill);
      }
      frost.reaches = part_dim(planes, shape, reading, 0, badge ? kBadgeFill : 0.0F, scratch) < kShort;
    }
    choice.short_count += frost.reaches ? 0 : 1;
  }
  return choice;
}

// Room for the largest part's window.
void fit_parts(std::span<const TextPart> parts, GroundScratch& scratch) {
  std::size_t most_pixels = 0;
  for (const TextPart& part : parts) {
    const auto across =
        static_cast<std::size_t>(std::max(0, part.card.right - part.card.left + (2 * kDetailReach)));
    const auto down =
        static_cast<std::size_t>(std::max(0, part.card.bottom - part.card.top + (2 * kDetailReach)));
    most_pixels = std::max(most_pixels, across * down);
  }
  scratch.fit(most_pixels);
}

}  // namespace

void GroundScratch::fit(std::size_t pixels) {
  for (std::vector<float>* plane : {&lightness, &dims}) {
    if (plane->size() < pixels) {
      plane->resize(pixels);
    }
  }
  if (work.size() < 2 * pixels) {
    work.resize(2 * pixels);
  }
  for (std::vector<std::uint8_t>* plane : {&coverage, &touching, &nearby, &passing}) {
    if (plane->size() < pixels) {
      plane->resize(pixels);
    }
  }
}

float least_dim(std::uint32_t ground, std::uint32_t text, std::uint32_t tint, std::uint32_t edge,
                float edge_alpha, double aim, float most) noexcept {
  const Reading reading = bounded(Reading{.text_luminance = static_cast<float>(luminance(text)),
                                          .tint = rgb_of(tint),
                                          .edge = rgb_of(edge),
                                          .edge_strength = 1.0F,
                                          .aim = aim});
  return pixel_dim(reading, rgb_of(ground), edge_alpha, most);
}

GroundChoice choose_ground(const GroundPlanes& planes, std::span<const TextPart> parts, const GroundAsk& ask,
                           GroundScratch& scratch) {
  fit_parts(parts, scratch);
  const std::span<const TextPart> shown = parts.first(std::min(parts.size(), kMostParts));
  KnownBlurs blurs;
  const auto choose = [&](const TextColours& colours) {
    return choose_for(planes, shown, ask, colours, blurs, scratch);
  };
  if (ask.colour == TextColour::White) {
    return choose(kWhiteText);
  }
  if (ask.colour == TextColour::Black) {
    return choose(kBlackText);
  }
  const GroundChoice white = choose(kWhiteText);
  if (white.short_count == 0 && white.change == 0.0) {
    return white;  // (black could only tie)
  }
  const GroundChoice black = choose(kBlackText);
  // Fewer lines short, then less change (by a margin over the color shown).
  const auto better = [](const GroundChoice& one, const GroundChoice& other, double margin) {
    return one.short_count < other.short_count ||
           (one.short_count == other.short_count && one.change < other.change * margin);
  };
  if (ask.showing == TextColour::Black) {
    return better(white, black, kSwitch) ? white : black;
  }
  if (ask.showing == TextColour::White) {
    return better(black, white, kSwitch) ? black : white;
  }
  return better(black, white, 1.0) ? black : white;
}

double clutter(const GroundPlanes& planes, const TextPart& part, std::size_t blur, GroundScratch& scratch) {
  fit_parts(std::span(&part, 1), scratch);
  const Shape shape = shape_of(planes, part, scratch);
  return detail_of(planes, shape, std::min(blur, kFrostBlurs.size() - 1), scratch);
}

}  // namespace foc::video::layout
