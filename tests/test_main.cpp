#include "testing.h"

#include <cstddef>
#include <exception>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace foc::test {
namespace {

struct Case {
  std::string name;
  TestFunction function;
};

std::vector<Case>& cases() {
  static std::vector<Case> registry;
  return registry;
}

int& failures() {
  static int count = 0;
  return count;
}

}  // namespace

Registrar::Registrar(std::string_view name, TestFunction function) {
  cases().push_back(Case{.name = std::string(name), .function = function});
}

void check(bool condition, std::string_view expression, std::source_location where) {
  if (condition) {
    return;
  }
  ++failures();
  std::cerr << "  FAILED " << where.file_name() << ':' << where.line() << ": " << expression << '\n';
}

bool heap_counts_exact() noexcept {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
  return false;  // (the standard library's iterator debugging allocates bookkeeping of its own)
#else
  return true;
#endif
}

int run_all(std::string_view only) {
  std::size_t ran = 0;
  for (const Case& test : cases()) {
    if (!only.empty() && test.name.find(only) == std::string::npos) {
      continue;
    }
    ++ran;
    const int before = failures();
    try {
      test.function();
    } catch (const std::exception& error) {
      ++failures();
      std::cerr << "  EXCEPTION " << error.what() << '\n';
    }
    std::cout << (failures() == before ? "[ ok ] " : "[FAIL] ") << test.name << '\n';
  }
  std::cout << ran << " tests, " << failures() << " failed checks\n";
  return failures();
}

}  // namespace foc::test

// foc_tests [part of a test's name]
int main(int argc, char** argv) {
  try {
    const std::span<char*> arguments(argv, static_cast<std::size_t>(argc));
    const std::string_view only = arguments.size() > 1 ? std::string_view(arguments[1]) : std::string_view();
    return foc::test::run_all(only) == 0 ? 0 : 1;
  } catch (...) {
    return 2;
  }
}
