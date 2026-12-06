// Text made without the heap (core/text/fixed_text.h): what fits its room asks the heap for
// nothing, what does not goes on to it whole, and either reads the same as std::format.
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include "core/diagnostics/own_heap.h"
#include "core/text/fixed_text.h"
#include "testing.h"

namespace {

using foc::FixedText;
using foc::Line;
using foc::say;

FOC_TEST(a_line_that_fits_its_room_reads_as_std_format_and_asks_the_heap_for_nothing) {
  constexpr double kRate = 59.94;
  constexpr std::uint64_t kBig = 18446744073709551615ULL;
  const std::uint64_t before = foc::own_heap::figures().allocations;
  {
    const Line line = say("now {} of {} ({:.1f} a second) {:#x} {}", 63, 60, kRate, 255U, kBig);
    FOC_CHECK(line == "now 63 of 60 (59.9 a second) 0xff 18446744073709551615");
    FOC_CHECK(!line.spilled());
    Line built;
    for (int index = 0; index < 5; ++index) {
      built.append("{}{}", built.empty() ? "" : ", ", index);
    }
    built.add(" and more");
    FOC_CHECK(built == "0, 1, 2, 3, 4 and more");
    // One inside another, as std::format would.
    const Line outer = say("[{}]", line);
    FOC_CHECK(outer.view().front() == '[' && outer.view().back() == ']' && outer.size() == line.size() + 2);
    const FixedText<8> exact("12345678");
    FOC_CHECK(exact == "12345678" && !exact.spilled());
  }
  FOC_CHECK_HEAP(foc::own_heap::figures().allocations - before == 0);
}

FOC_TEST(text_longer_than_its_room_goes_on_to_the_heap_whole) {
  const FixedText<8> longer("{} and {}", "123456", "7890");
  FOC_CHECK(longer.spilled());
  FOC_CHECK(longer == "123456 and 7890");
  FixedText<4> grown("abc");
  grown.append("{}", "defgh");
  FOC_CHECK(grown.spilled() && grown == "abcdefgh");
  const std::string paragraph(1000, 'x');
  const Line whole = say("<{}>", paragraph);
  FOC_CHECK(whole.spilled() && whole.size() == 1002 && whole.view().substr(1, 1000) == paragraph);
  FOC_CHECK(std::format("{}|{:>6}", longer, FixedText<4>("ab")) == "123456 and 7890|    ab");
}

}  // namespace
