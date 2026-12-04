// Tiny self-contained test harness (no third-party framework to fetch or pin).
//
//   FOC_TEST(name) { FOC_CHECK(1 + 1 == 2); }
//
// Tests self-register; test_main.cpp runs them all and returns non-zero on failure.
#pragma once

#include <optional>
#include <source_location>
#include <string_view>
#include <utility>

namespace foc::test {

using TestFunction = void (*)();

class Registrar {
 public:
  Registrar(std::string_view name, TestFunction function);
};

// Records a failure (and keeps going) when `condition` is false.
void check(bool condition, std::string_view expression,
           std::source_location where = std::source_location::current());

// Unwraps an optional. If it is empty, records a failure and returns a
// default-constructed value, so one unexpected nullopt fails the test instead of
// taking the whole test run down.
template <typename Value>
[[nodiscard]] Value value_or_fail(std::optional<Value> optional,
                                  std::source_location where = std::source_location::current()) {
  check(optional.has_value(), "optional holds a value", where);
  return optional ? std::move(*optional) : Value{};
}

// Whether what our code asks of the heap is counted exactly (own_heap): not in a build with
// the standard library's iterator debugging, which allocates bookkeeping of its own whenever
// a container is made or moved - CI's debug tests (2026-12-04: every "nothing asked" check
// failed there, none in release). Release builds - local, and CI's packaging - check them.
// (Decided in test_main.cpp: out of sight of a test's own analysis, which would otherwise
// see the counts a check passes over as never read.)
[[nodiscard]] bool heap_counts_exact() noexcept;

// Runs every registered test; returns the number of failed checks.
// Every test, or only those whose names contain `only` when it is not empty.
[[nodiscard]] int run_all(std::string_view only = {});

}  // namespace foc::test

// NOLINTBEGIN(cppcoreguidelines-macro-usage): registration and expression stringification need macros.
#define FOC_TEST(name)                                                               \
  static void foc_test_##name();                                                     \
  static const ::foc::test::Registrar foc_registrar_##name(#name, &foc_test_##name); \
  static void foc_test_##name()

#define FOC_CHECK(expression) ::foc::test::check(static_cast<bool>(expression), #expression)

// A check of what our code asked of the heap: made where that is counted exactly (see
// heap_counts_exact), and passed over where a debug standard library asks for its own.
#define FOC_CHECK_HEAP(expression) \
  ::foc::test::check(!::foc::test::heap_counts_exact() || static_cast<bool>(expression), #expression)
// NOLINTEND(cppcoreguidelines-macro-usage)
