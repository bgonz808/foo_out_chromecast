// A test aid: the presets a visualizer copy reads, in the events with their time - which
// preset projectM drew when (its presets are entries of its data.zip, read through the
// copy's ReadFile). Off, the copy's reads only pass through.
#pragma once

#include <SDK/foobar2000.h>

namespace foc {

// The copy's ReadFile answered here (its import table: core/video/host/import_redirect.h).
void watch_copy_reads(HMODULE copy);

// On: each preset read is an event ("Visualizer read: <entry>"). The picture test sets it
// (picture_test_note_reads).
void set_note_reads(bool on) noexcept;

}  // namespace foc
