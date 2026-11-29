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
// NOLINTEND(cppcoreguidelines-macro-usage)
