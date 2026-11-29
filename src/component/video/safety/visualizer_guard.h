// Crash containment for hosted visualizers, first part: a tripwire.
//
// A visualizer runs inside foobar2000 (as a private copy, vis_host.h); if it crashes,
// foobar2000 goes down with it. So before a copy is loaded, a line on disk (written
// through, not through foobar2000's configuration, which is saved later) says which
// component - and which version of it - the copy's module is. foobar2000's own crash
// report names the modules in the crashing stack. At the next start, a crash report
// whose stack runs through a copy blames that component: it is not hosted again at that
// version of it and of this component (either one changing gives it another try), and
// the report and its minidump are kept in our folder for later.
#pragma once

#include <optional>
#include <string>

namespace foc::visualizer_guard {

// Before the copy of `original` (a component's DLL) is loaded from `copy_file`.
void note_copy(const std::wstring& copy_file, const std::wstring& original);

// Why `original`, as it is now, is not to be hosted (it crashed foobar2000 before); none
// if it may be.
[[nodiscard]] std::optional<std::string> blocked(const std::wstring& original);

}  // namespace foc::visualizer_guard
