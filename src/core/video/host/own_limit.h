// A visualizer's own frame-rate limit, kept in its settings, raised for the cast (the user, 2026-12-21:
// "raise SA's limit in the cast copy"). Below the cast's frame rate, a visualizer on a schedule of its
// own declines every frame that comes sooner than its limit lets it draw (answer_watch.h: its own pace),
// and its clock cannot be made to run faster: the counter it paces by would run ahead of the music for
// the rest of the cast, and whatever it times by it with it. So the cast's copy of its settings - never
// the one its own panel keeps - is given a limit no lower than the cast's rate; a limit above the frames
// asked is harmless (it draws when asked).
//
// The settings are JSON (the Spectrum Analyzer's: {"schemaVersion":3,"refreshRateLimit":60,...}): the
// number is found at the top level only, as a key, and only a whole number is changed.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace foc::video {

namespace own_limit_detail {

[[nodiscard]] inline char char_at(const std::vector<std::byte>& json, std::size_t at) noexcept {
  return static_cast<char>(json[at]);
}

[[nodiscard]] inline std::size_t past_spaces(const std::vector<std::byte>& json, std::size_t at) noexcept {
  while (at < json.size() && (char_at(json, at) == ' ' || char_at(json, at) == '\t' ||
                              char_at(json, at) == '\n' || char_at(json, at) == '\r')) {
    ++at;
  }
  return at;
}

[[nodiscard]] inline bool is_key(const std::vector<std::byte>& json, std::size_t from, std::size_t to,
                                 std::string_view key) noexcept {
  if (to - from != key.size()) {
    return false;
  }
  for (std::size_t at = 0; at < key.size(); ++at) {
    if (char_at(json, from + at) != key[at]) {
      return false;
    }
  }
  return true;
}

// The digits of the whole number after a key's closing quote at `quote`, if that is what follows.
[[nodiscard]] inline std::optional<std::pair<std::size_t, std::size_t>> number_after(
    const std::vector<std::byte>& json, std::size_t quote) noexcept {
  constexpr std::size_t kMostDigits = 9;  // (within 32 bits)
  const std::size_t colon = past_spaces(json, quote + 1);
  if (colon >= json.size() || char_at(json, colon) != ':') {
    return std::nullopt;  // a value, not a key
  }
  const std::size_t first = past_spaces(json, colon + 1);
  std::size_t end = first;
  while (end < json.size() && char_at(json, end) >= '0' && char_at(json, end) <= '9') {
    ++end;
  }
  const std::size_t after = past_spaces(json, end);
  if (end == first || end - first > kMostDigits || after >= json.size() ||
      (char_at(json, after) != ',' && char_at(json, after) != '}')) {
    return std::nullopt;  // not a whole number (30.5, 3e1, "30", true, -1)
  }
  return std::pair{first, end};
}

}  // namespace own_limit_detail

// Where the string that begins after the quote at `from` - 1 ends: its closing quote; none if never.
[[nodiscard]] inline std::optional<std::size_t> string_end(const std::vector<std::byte>& json,
                                                           std::size_t from) noexcept {
  std::size_t quote = from;
  while (quote < json.size() && own_limit_detail::char_at(json, quote) != '"') {
    quote += own_limit_detail::char_at(json, quote) == '\\' ? 2 : 1;
  }
  return quote < json.size() ? std::optional(quote) : std::nullopt;
}

// Where the whole number of the top-level `key` of the JSON object `json` is: its digits [first, end).
[[nodiscard]] inline std::optional<std::pair<std::size_t, std::size_t>> top_level_number(
    const std::vector<std::byte>& json, std::string_view key) noexcept {
  std::size_t depth = 0;
  for (std::size_t at = 0; at < json.size(); ++at) {
    const char here = own_limit_detail::char_at(json, at);
    if (here == '"') {
      const std::optional<std::size_t> quote = string_end(json, at + 1);
      if (!quote) {
        return std::nullopt;
      }
      if (depth == 1 && own_limit_detail::is_key(json, at + 1, *quote, key)) {
        if (const auto digits = own_limit_detail::number_after(json, *quote); digits) {
          return digits;
        }
      }
      at = *quote;
    } else if (here == '{' || here == '[') {
      ++depth;
    } else if ((here == '}' || here == ']') && depth-- == 0) {
      return std::nullopt;
    }
  }
  return std::nullopt;
}

// Raises the top-level whole number `key` of the JSON object `json` to `at_least` where it is lower:
// what it was; none when it is not there, not a whole number, or not lower (`json` unchanged).
[[nodiscard]] inline std::optional<std::uint32_t> raise_top_level_number(std::vector<std::byte>& json,
                                                                         std::string_view key,
                                                                         std::uint32_t at_least) {
  constexpr std::uint32_t kTen = 10;
  const std::optional<std::pair<std::size_t, std::size_t>> digits = top_level_number(json, key);
  if (!digits) {
    return std::nullopt;
  }
  std::uint32_t was = 0;
  for (std::size_t at = digits->first; at < digits->second; ++at) {
    was = (was * kTen) + static_cast<std::uint32_t>(own_limit_detail::char_at(json, at) - '0');
  }
  if (was >= at_least) {
    return std::nullopt;
  }
  const std::string now = std::to_string(at_least);
  std::vector<std::byte> raised;
  raised.reserve(json.size() - (digits->second - digits->first) + now.size());
  raised.insert(raised.end(), json.begin(), json.begin() + static_cast<std::ptrdiff_t>(digits->first));
  for (const char digit : now) {
    raised.push_back(static_cast<std::byte>(digit));
  }
  raised.insert(raised.end(), json.begin() + static_cast<std::ptrdiff_t>(digits->second), json.end());
  json = std::move(raised);
  return was;
}

}  // namespace foc::video
