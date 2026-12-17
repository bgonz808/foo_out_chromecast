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

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace foc::visualizer_guard {

// Before the copy of `original` (a component's DLL) is loaded from `copy_file`.
void note_copy(const std::wstring& copy_file, const std::wstring& original);

// The settings an element of `original` is hosted at from now ("3600x1280 60/s"): what a
// crash through its copy is counted against. Written through to the disk when they change.
void note_settings(const std::wstring& original, const std::string& settings);

// Why `original`, as it is now, is not to be hosted at `settings` just now (it crashed
// foobar2000 there twice, lately); none if it may be.
[[nodiscard]] std::optional<std::string> blocked(const std::wstring& original, const std::string& settings);

// For the Visualizers page: what is kept against a component (by its DLL's name, lower case,
// without ".dll") - its crashes at the settings it crashed at last, and whether it is held
// there now.
struct Marks {
  std::uint64_t count = 0;       // crashes in a row at `settings` (0: none kept)
  std::string settings;          // "3600x1280 60/s"; empty if not known
  std::string report;            // the last one's report ("failure_00000014")
  bool held = false;             // held at those settings now (a day, or until the switch turns)
  std::uint64_t held_until = 0;  // when the hold ends at the latest (seconds since 1970)
};
[[nodiscard]] Marks marks_of(const std::string& component);
// Forgets what is kept against a component (the page's Reset): hosted anywhere again.
void forget_marks(const std::string& component);

// The crash reports kept in our folder (a crash through a copy), newest first, at most `most`.
struct PastCrash {
  std::int64_t written = 0;  // the report's time (FILETIME ticks, UTC)
  std::string component;
  std::string report;
};
[[nodiscard]] std::vector<PastCrash> past_crashes(std::size_t most);
// The folder they are kept in.
[[nodiscard]] std::wstring crashes_folder();

}  // namespace foc::visualizer_guard
