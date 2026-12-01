#include "resource_ledger.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace foc::resources {
namespace {

std::array<std::atomic<std::int64_t>, kKinds>& counts() noexcept {
  static std::array<std::atomic<std::int64_t>, kKinds> all{};
  return all;
}

constexpr std::array<std::string_view, kKinds> kNames{"idle markers", "on-demand states", "watched surfaces",
                                                      "OpenGL targets", "GDI canvases",    "shared rings",
                                                      "hosted visualizers", "drawing threads' timers"};

}  // namespace

void made(Kind kind) noexcept {
  counts().at(static_cast<std::size_t>(kind)).fetch_add(1, std::memory_order_relaxed);
}

void gone(Kind kind) noexcept {
  counts().at(static_cast<std::size_t>(kind)).fetch_sub(1, std::memory_order_relaxed);
}

std::array<std::int64_t, kKinds> held() noexcept {
  std::array<std::int64_t, kKinds> now{};
  for (std::size_t kind = 0; kind < kKinds; ++kind) {
    now.at(kind) = counts().at(kind).load(std::memory_order_relaxed);
  }
  return now;
}

std::string text() {
  std::string words;
  const std::array<std::int64_t, kKinds> now = held();
  for (std::size_t kind = 0; kind < kKinds; ++kind) {
    if (now.at(kind) != 0) {
      words += std::format("{}{} {}", words.empty() ? "" : ", ", kNames.at(kind), now.at(kind));
    }
  }
  return words.empty() ? std::string("nothing") : words;
}

}  // namespace foc::resources
