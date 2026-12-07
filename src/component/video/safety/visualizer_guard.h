// Crash containment for hosted visualizers, first part: a tripwire.
//
// A visualizer runs inside foobar2000 (as a private copy, vis_host.h); if it crashes,
// foobar2000 goes down with it. So before a copy is loaded, a line on disk (written
// through, not through foobar2000's configuration, which is saved later) says which
// component - and which version of it - the copy's module is. foobar2000's own crash
// report names the modules in the crashing stack. At the next start, a crash report
// whose stack runs through a copy blames that component, and the report and its minidump
// are kept in our folder for later. A crash is a trigger only when it repeats at the same
// settings (the size and rate the visualizer was hosted at), at the same version of it and
// of this component: then it is not hosted at those settings for a while - a day, or until
// the switch that sends the picture is turned off and on, or either version changes; at
// any other settings it is. One crash alone is told, not held against it (the user,
// 2026-12-06: "repeat crashes at specific settings, should be the trigger, not a one-time
// LATCH to unusable"; "don't lock us out in perpetuity! Let alone after a single crash").
#pragma once

#include <optional>
#include <string>

namespace foc::visualizer_guard {

// Before the copy of `original` (a component's DLL) is loaded from `copy_file`.
void note_copy(const std::wstring& copy_file, const std::wstring& original);

// The settings an element of `original` is hosted at from now ("3600x1280 60/s"): what a
// crash through its copy is counted against. Written through to the disk when they change.
void note_settings(const std::wstring& original, const std::string& settings);

// Why `original`, as it is now, is not to be hosted at `settings` just now (it crashed
// foobar2000 there twice, lately); none if it may be.
[[nodiscard]] std::optional<std::string> blocked(const std::wstring& original, const std::string& settings);

}  // namespace foc::visualizer_guard
