// What resume.cpp offers the rest of the component (the note left at shutdown).
#pragma once

#include <cstdint>

namespace foc::resume {

// The output, as it goes away with foobar2000 closing: everything it had read was sent, and
// the device now holds `held_ms` of it unplayed. The note for the next start says so (in
// place of the once-a-second figures it would have). Any thread.
void held_at_close(std::uint32_t held_ms);

// This run began while the device was still playing what it was left with: the first
// stream is to continue it. Until the first stream is made. Any thread.
[[nodiscard]] bool handing_over() noexcept;
// The same, asked by the output as it makes its first stream; true once.
[[nodiscard]] bool take_first_stream() noexcept;

// The position is still to be moved to where the device's old stream ends: the output
// makes no stream before that seek has reached it (a stream begun before it would be
// thrown away by it - and with it what the device still plays). Any thread.
[[nodiscard]] bool seek_due() noexcept;
// The output: a flush came with no stream made yet - the seek, if one was due.
void seek_landed() noexcept;

}  // namespace foc::resume
