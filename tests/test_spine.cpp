// A jewel case's spine (core/video/layout/spine.h): its three parts' places along it, their ends
// trimmed, its ground's colors from a cover's edges, and the text's ink on them.
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "core/video/layout/spine.h"
#include "testing.h"

namespace {

using foc::video::layout::Box;
using foc::video::layout::make_spine_art;
using foc::video::layout::spine_ink_black;
using foc::video::layout::spine_scrim;
using foc::video::layout::spine_spans;
using foc::video::layout::spine_trimmed;
using foc::video::layout::SpineArt;
using foc::video::layout::SpineSpans;

constexpr float kGap = 20.0F;
constexpr float kLength = 1000.0F;
constexpr float kLeast = 0.7F;

bool near(float one, float other) {
  return std::fabs(one - other) < 0.01F;
}

FOC_TEST(spine_parts_at_start_middle_and_end) {
  const SpineSpans spans = spine_spans({100.0F, 200.0F, 100.0F}, kLength, kGap, kLeast);
  FOC_CHECK(near(spans.scale, 1.0F));
  FOC_CHECK(near(spans.parts[0].start, 0.0F) && near(spans.parts[0].room, 100.0F));
  FOC_CHECK(near(spans.parts[1].start, 400.0F) && near(spans.parts[1].room, 200.0F));
  FOC_CHECK(near(spans.parts[2].start, 900.0F) && near(spans.parts[2].room, 100.0F));
}

FOC_TEST(spine_middle_moves_aside_from_a_long_start) {
  const SpineSpans spans = spine_spans({500.0F, 200.0F, 100.0F}, kLength, kGap, kLeast);
  FOC_CHECK(near(spans.parts[1].start, 520.0F));
  FOC_CHECK(spans.parts[1].start + spans.parts[1].room <= spans.parts[2].start - kGap + 0.01F);
}

FOC_TEST(spine_too_long_is_smaller_then_cut) {
  // Smaller: 1800 wide in 960 of room is under the least size, so each is cut to a third.
  const SpineSpans spans = spine_spans({600.0F, 600.0F, 600.0F}, kLength, kGap, kLeast);
  FOC_CHECK(near(spans.scale, kLeast));
  FOC_CHECK(near(spans.parts[0].room, 320.0F) && near(spans.parts[1].room, 320.0F) &&
            near(spans.parts[2].room, 320.0F));
  FOC_CHECK(near(spans.parts[1].start, 340.0F) && near(spans.parts[2].start, 680.0F));
  // Only smaller: 1200 in 960.
  const SpineSpans smaller = spine_spans({400.0F, 400.0F, 400.0F}, kLength, kGap, kLeast);
  FOC_CHECK(near(smaller.scale, 0.8F) && near(smaller.parts[2].room, 320.0F));
}

FOC_TEST(spine_alone_or_empty) {
  const SpineSpans middle = spine_spans({0.0F, 200.0F, 0.0F}, kLength, kGap, kLeast);
  FOC_CHECK(near(middle.parts[1].start, 400.0F) && near(middle.parts[0].room, 0.0F) &&
            near(middle.parts[2].room, 0.0F));
  const SpineSpans none = spine_spans({0.0F, 0.0F, 0.0F}, kLength, kGap, kLeast);
  FOC_CHECK(near(none.scale, 1.0F) && near(none.parts[1].room, 0.0F));
}

FOC_TEST(spine_text_trimmed_of_separators) {
  FOC_CHECK(spine_trimmed(L"Label \u00B7 ") == L"Label");
  FOC_CHECK(spine_trimmed(L" \u00B7 CAT-123") == L"CAT-123");
  FOC_CHECK(spine_trimmed(L"  - ").empty());
  FOC_CHECK(spine_trimmed(L"AC/DC") == L"AC/DC");
}

FOC_TEST(spine_art_from_the_edges) {
  // 100 x 100: the left 3 columns red, the right 3 blue, the rest green; the top half's right edge white.
  constexpr std::uint32_t kSide = 100;
  std::vector<std::byte> pixels(static_cast<std::size_t>(kSide) * kSide * 4);
  for (std::uint32_t row = 0; row < kSide; ++row) {
    for (std::uint32_t column = 0; column < kSide; ++column) {
      std::array<std::uint8_t, 4> bgra{0, 255, 0, 255};
      if (column < 3) {
        bgra = {0, 0, 255, 255};
      } else if (column >= kSide - 3) {
        bgra = row < kSide / 2 ? std::array<std::uint8_t, 4>{255, 255, 255, 255}
                               : std::array<std::uint8_t, 4>{255, 0, 0, 255};
      }
      for (std::size_t channel = 0; channel < bgra.size(); ++channel) {
        pixels.at((((static_cast<std::size_t>(row) * kSide) + column) * 4) + channel) =
            std::byte{bgra.at(channel)};
      }
    }
  }
  SpineArt art;
  make_spine_art(pixels, kSide, kSide, Box{.left = 0.0F, .top = 0.0F, .right = 1.0F, .bottom = 1.0F}, art);
  FOC_CHECK(art.known);
  FOC_CHECK(art.left.front() == 0xFF0000 && art.left.back() == 0xFF0000);
  FOC_CHECK(art.right.front() == 0xFFFFFF && art.right.back() == 0x0000FF);
  // Ink: black on white, white on dark blue; the mixed strip reads better in white.
  FOC_CHECK(spine_ink_black(std::span(art.right).first(SpineArt::kSteps / 2)));
  FOC_CHECK(!spine_ink_black(std::span(art.right).last(SpineArt::kSteps / 2)));
  // White text over the white half needs a dark band; over the blue alone, none.
  FOC_CHECK(spine_scrim(art.right, 0xFFFFFF, 0x000000, 3.0) > 0.3F);
  FOC_CHECK(spine_scrim(std::span(art.right).last(SpineArt::kSteps / 2), 0xFFFFFF, 0x000000, 3.0) == 0.0F);
}

FOC_TEST(spine_art_of_nothing_is_unknown) {
  SpineArt art;
  make_spine_art({}, 0, 0, Box{.left = 0.0F, .top = 0.0F, .right = 1.0F, .bottom = 1.0F}, art);
  FOC_CHECK(!art.known);
}

}  // namespace
