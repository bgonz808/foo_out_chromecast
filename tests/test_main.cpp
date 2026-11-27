#include "testing.h"

#include <exception>
#include <iostream>
#include <string>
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

int run_all() {
  for (const Case& test : cases()) {
    const int before = failures();
    try {
      test.function();
    } catch (const std::exception& error) {
      ++failures();
      std::cerr << "  EXCEPTION " << error.what() << '\n';
    }
    std::cout << (failures() == before ? "[ ok ] " : "[FAIL] ") << test.name << '\n';
  }
  std::cout << cases().size() << " tests, " << failures() << " failed checks\n";
  return failures();
}

}  // namespace foc::test

int main() {
  try {
    return foc::test::run_all() == 0 ? 0 : 1;
  } catch (...) {
    return 2;
  }
}
