// The names of the copies of a visualizer's DLL that we load ("foc-vis-copy-<process>-
// <number>", vis_host.cpp), found in a piece of text: a foobar2000 crash report names
// the modules on the crashed thread's stack, and the guard (visualizer_guard.cpp) reads
// from it which hosted visualizer was in a crash.
//
// By hand, not by the C++ library's regular expressions: this one pattern was their only
// use, and they were 24 KB of each DLL (binary-size-2026-12-01.txt).
#pragma once

#include <set>
#include <string>
#include <string_view>

namespace foc::video {

// What every copy's name begins with; a process id and a number follow, a '-' between.
inline constexpr std::string_view kCopyNameStem = "foc-vis-copy-";

// Every copy's name in `text`, once each: the stem, one or more digits, '-', one or
// more digits - as many digits as there are (a name is not cut short), and nothing
// less (the stem alone, or with one number, is not a copy's name).
[[nodiscard]] std::set<std::string> copy_names_in(std::string_view text);

}  // namespace foc::video
