// Compiler attributes used across the code base.
#pragma once

// NOLINTBEGIN(cppcoreguidelines-macro-usage): attributes cannot be spelled any other way.

// Marks a parameter (or, after a member function's qualifiers, `this`) whose
// lifetime bounds the returned reference/view. Lets -Wlifetime-safety diagnose
// callers that keep the result past the object it points into.
#ifdef __clang__
#define FOC_LIFETIMEBOUND [[clang::lifetimebound]]
#else
#define FOC_LIFETIMEBOUND
#endif

// A promise that, inside the function, nothing else reaches the memory this pointer
// reaches. Without it the compiler must assume an output buffer might overlap an
// input, and either tests for that at run time or gives up vectorising the loop.
#define FOC_RESTRICT __restrict

// NOLINTEND(cppcoreguidelines-macro-usage)
