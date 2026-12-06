// The process's resources as an ETW event (trace.h: Resources), for a trace to read what the
// Resources page shows - without the page, and without anyone looking at it (the user,
// 2026-12-06: "your ETW or other reads/insights are the best bet").
//
// Only while a trace session has our provider on: trace.cpp's enable callback calls
// follow() (the component sets it as trace's listener), which makes a thread pool timer then
// and closes it when the last session goes. Built with the component and the tests, like
// own_heap.cpp (whose counts it reads), not into foc_core.
// Without a session nothing runs and nothing is kept - no thread, no timer, no buffer.
//
// What a sample costs: a dozen counters read (process times and cycles, memory, handles,
// GDI/USER objects, our heap's and our copies' counts) - a few microseconds; ~0.2 KB of
// trace a sample. Once a second by default; ten times a second for a session that asks
// for it (trace.h, kKeywordResourcesFast).
#pragma once

#include <chrono>

namespace foc::resource_sampler {

// From ETW's enable callback (trace.cpp): sampling on every `period`, or off - and off,
// every sample being written finished, as the provider is unregistered.
void follow(bool on, std::chrono::milliseconds period) noexcept;

}  // namespace foc::resource_sampler
