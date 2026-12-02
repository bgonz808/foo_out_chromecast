// The processor time this component's own threads have used, from Windows' figures for
// each of them.
//
// Every thread we start names itself as it begins (core/thread_name.h); naming one
// registers it here, and as it ends its time so far is kept and it is let go. So the
// figure is exact for our threads: the picture, the encoder's feed, the stream to the
// device, the session, the visualizer copies we host (their drawing is the visualizer's
// code, on our thread, for the cast). Not in it: what foobar2000's main thread does for
// us (our pages, our callbacks), nor the threads Media Foundation and the graphics
// driver start on our behalf - those are read from outside, by thread (foc_perf.py
// threads).
#pragma once

#include <cstdint>

namespace foc::own_threads {

// The calling thread is ours: counted until it ends. Called once, as it begins.
void register_this_thread() noexcept;

// Kernel and user time of all our threads, live and ended, in 100 ns; and how many are
// running now. Any thread.
struct Figures {
  std::uint64_t ticks = 0;
  std::uint32_t threads = 0;
};
[[nodiscard]] Figures figures() noexcept;

}  // namespace foc::own_threads
