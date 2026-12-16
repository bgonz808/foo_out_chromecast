// What MSVC has for ARM64EC, clang lacks, and the foobar2000 SDK's headers call: said to exist, so that
// tools/analyze.py --arm64ec can read our sources as that build does. Nothing here does anything, so it
// must not get into anything that is built: no build includes it, and clang refuses to make code of a
// call to it ("error" is told where code is made, which an analysis never does).
#pragma once
#pragma clang system_header
#ifndef FOC_ANALYSIS_ONLY
#error "Only for tools/analyze.py: nothing that is built may include this"
#endif

extern "C" __attribute__((error("a stand-in of the analysis got into a build"))) unsigned long long __rdtsc();
