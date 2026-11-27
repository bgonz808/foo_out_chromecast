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

// NOLINTEND(cppcoreguidelines-macro-usage)
