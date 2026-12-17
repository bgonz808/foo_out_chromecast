// The copies of a visualizer named in a crash report (core/video/host/copy_names.h): what
// the regular expression "foc-vis-copy-[0-9]+-[0-9]+" found until 0.0.71, found by hand
// since - the same names from the same text, and no more.
#include <set>
#include <string>
#include <string_view>

#include "core/video/host/copy_names.h"
#include "testing.h"

namespace {

using foc::video::copy_names_in;
using Names = std::set<std::string>;

FOC_TEST(copy_names_are_found_whole_and_once_each) {
  constexpr std::string_view kReport =
      "Stack dump analysis:\n"
      "Address: 00007FFB12345678h (foc-vis-copy-18244-3+0001A2B0h), symbol: \"Draw\"\n"
      "Address: 00007FFB12349999h (foc-vis-copy-18244-3+0002C000h)\n"
      "Address: 00007FFB00001111h (foc-vis-copy-18244-12+00000040h)\n"
      "Address: 00007FFA99990000h (foo_vis_spectrum_analyzer+00010000h)\n";
  FOC_CHECK(copy_names_in(kReport) == (Names{"foc-vis-copy-18244-3", "foc-vis-copy-18244-12"}));
  // A name takes all its digits (not "…-1" out of "…-12"), and ends at the first thing
  // that is not one.
  FOC_CHECK(copy_names_in("foc-vis-copy-7-45.dll") == Names{"foc-vis-copy-7-45"});
  FOC_CHECK(copy_names_in("x foc-vis-copy-0-0") == Names{"foc-vis-copy-0-0"});
  FOC_CHECK(copy_names_in("foc-vis-copy-1-2foc-vis-copy-3-4") ==
            (Names{"foc-vis-copy-1-2", "foc-vis-copy-3-4"}));
}

// As a real report has them (2026-12-02: MilkDrop 2, hosted as the second copy of that
// run, brought the player down as its window was destroyed; the first copy, the Spectrum
// Analyzer, was loaded and not on the stack). The guard must name the one and only the one.
FOC_TEST(copy_names_in_a_real_crash_report_s_stack) {
  constexpr std::string_view kStack =
      "Stack dump analysis:\n"
      "Address: 00007FFB48A456CAh (KERNELBASE+C56CAh), symbol: \"RaiseException\" (+8Ah)\n"
      "Address: 00007FFB3D097F7Ah (shared+7F7Ah), symbol: \"uBugCheck\" (+1Ah)\n"
      "Address: 00007FF6A6B93D3Ah (foobar2000+53D3Ah)\n"
      "Address: 00007FFAC4B4C17Bh (foc-vis-copy-9424-1+5C17Bh)\n"
      "Address: 00007FFAC4CBFE28h (foc-vis-copy-9424-1+1CFE28h), symbol: \"foobar2000_get_interface\" "
      "(+163FF8h)\n"
      "Address: 00007FFB48E42584h (win32u+2584h), symbol: \"NtUserDestroyWindow\" (+14h)\n"
      "Address: 00007FFAE180ACEFh (foo_out_chromecast+DACEFh), symbol: \"foobar2000_get_interface\" "
      "(+D95FFh)\n";
  FOC_CHECK(copy_names_in(kStack) == Names{"foc-vis-copy-9424-1"});
}

FOC_TEST(what_is_not_a_copy_s_name_is_not_found) {
  FOC_CHECK(copy_names_in("").empty());
  FOC_CHECK(copy_names_in("no copies were in this crash").empty());
  FOC_CHECK(copy_names_in("foc-vis-copy-").empty());       // the stem alone
  FOC_CHECK(copy_names_in("foc-vis-copy-123").empty());    // one number
  FOC_CHECK(copy_names_in("foc-vis-copy-123-").empty());   // and a dash, no second
  FOC_CHECK(copy_names_in("foc-vis-copy--5").empty());     // no first
  FOC_CHECK(copy_names_in("foc-vis-copy-12a-5").empty());  // a letter in the first
  FOC_CHECK(copy_names_in("foc-vis-copy-*.dll").empty());  // the pattern files are looked for by
  FOC_CHECK(copy_names_in("FOC-VIS-COPY-1-2").empty());    // (the report writes them as they are)
  // A false start does not hide a name right after it.
  FOC_CHECK(copy_names_in("foc-vis-copy-foc-vis-copy-9-1") == Names{"foc-vis-copy-9-1"});
  FOC_CHECK(copy_names_in("foc-vis-copy-4-foc-vis-copy-4-2") == Names{"foc-vis-copy-4-2"});
}

}  // namespace
