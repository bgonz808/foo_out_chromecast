// What resume.cpp offers the rest of the component (the note left at shutdown).
#pragma once

#include <cstdint>

namespace foc::resume {

// The output, as it goes away with foobar2000 closing: everything it had read was sent, and
// the device now holds `held_ms` of it unplayed. The note for the next start says so (in
// place of the once-a-second figures it would have). Any thread.
void held_at_close(std::uint32_t held_ms);

}  // namespace foc::resume
