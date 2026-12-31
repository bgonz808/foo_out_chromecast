// The bridge over a restart of foobar2000 in the middle of a cast: for a while the device is
// sent more than its buffer setting says, so that it plays on while foobar2000 is away. How
// much is this player's own figure: the longest of its last restarts, from closing to the
// device playing again (component/restart/restart_report.cpp measures each), and a guard.
#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>

namespace foc::restart_bridge {

inline constexpr std::size_t kKept = 4;
// The last restarts of this player, ms from closing to playing again, the newest first; 0: none.
using History = std::array<std::uint32_t, kKept>;

inline constexpr std::uint32_t kLeastMs = 4000;
inline constexpr std::uint32_t kMostMs = 30000;

// How much the device is to hold as foobar2000 closes. `startup_ms`: how long this run of
// foobar2000 took to have its user interface up (0: not known) - what there is to go by
// before any restart has been measured.
[[nodiscard]] constexpr std::uint32_t target_ms(const History& history, std::uint32_t startup_ms) noexcept {
  constexpr std::uint32_t kLeastGuardMs = 1500;
  constexpr std::uint32_t kGuardShare = 4;            // a quarter on top
  constexpr std::uint32_t kUnmeasuredStartMs = 4000;  // closing, the LOAD and the device's start
  const std::uint32_t longest = std::ranges::max(history);
  if (longest == 0) {
    return std::clamp((std::min(startup_ms, kMostMs) * 2) + kUnmeasuredStartMs, kLeastMs, kMostMs);
  }
  const std::uint32_t measured = std::min(longest, kMostMs);
  return std::clamp(measured + std::max(kLeastGuardMs, measured / kGuardShare), kLeastMs, kMostMs);
}

// `history` with a restart just measured at its front (restarts that took over a minute are
// no restart to bridge: not kept).
[[nodiscard]] constexpr History with(const History& history, std::uint32_t restart_ms) noexcept {
  constexpr std::uint32_t kNoRestartMs = 60000;
  if (restart_ms == 0 || restart_ms > kNoRestartMs) {
    return history;
  }
  History next{};
  next.front() = restart_ms;
  std::copy_n(history.begin(), kKept - 1, next.begin() + 1);
  return next;
}

// As kept in the configuration: "2540,2680,0,0".
[[nodiscard]] inline std::string encode(const History& history) {
  std::string text;
  for (const std::uint32_t ms : history) {
    text += (text.empty() ? "" : ",") + std::to_string(ms);
  }
  return text;
}

[[nodiscard]] inline History decode(std::string_view text) noexcept {
  History history{};
  for (std::uint32_t& ms : history) {
    const std::size_t comma = text.find(',');
    const std::string_view part = text.substr(0, comma);
    std::uint32_t value = 0;
    const char* const last = std::to_address(part.end());
    const auto [end, error] = std::from_chars(std::to_address(part.begin()), last, value);
    if (error != std::errc{} || end != last) {
      return History{};  // not ours: start over
    }
    ms = value;
    if (comma == std::string_view::npos) {
      break;
    }
    text.remove_prefix(comma + 1);
  }
  return history;
}

}  // namespace foc::restart_bridge
