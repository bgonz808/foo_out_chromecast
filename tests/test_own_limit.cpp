// A visualizer's own frame-rate limit raised in the cast's copy of its settings
// (core/video/host/own_limit.h): the top-level whole number only, raised only where lower.
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/video/host/own_limit.h"
#include "testing.h"

namespace {

using foc::video::raise_top_level_number;

constexpr std::string_view kKey = "refreshRateLimit";

std::vector<std::byte> bytes_of(std::string_view text) {
  std::vector<std::byte> bytes;
  for (const char letter : text) {
    bytes.push_back(static_cast<std::byte>(letter));
  }
  return bytes;
}

std::string text_of(const std::vector<std::byte>& bytes) {
  std::string text;
  for (const std::byte letter : bytes) {
    text.push_back(static_cast<char>(letter));
  }
  return text;
}

// What raising `key` in `json` to `at_least` gives: what it was, and the JSON then.
struct Raised {
  std::optional<std::uint32_t> was;
  std::string json;
};
Raised raise(std::string_view json, std::uint32_t at_least) {
  std::vector<std::byte> bytes = bytes_of(json);
  const std::optional<std::uint32_t> was = raise_top_level_number(bytes, kKey, at_least);
  return Raised{.was = was, .json = text_of(bytes)};
}

FOC_TEST(a_spectrum_analyzer_limit_below_the_cast_is_raised_to_it) {
  // As the Spectrum Analyzer 0.14.0 keeps it (a nested key of the same name is left alone).
  const Raised raised =
      raise(R"({"schemaVersion":3,"refreshRateLimit":30,"config":{"refreshRateLimit":5}})", 60);
  FOC_CHECK(raised.was == 30U);
  FOC_CHECK(raised.json == R"({"schemaVersion":3,"refreshRateLimit":60,"config":{"refreshRateLimit":5}})");
  const Raised wider = raise(R"({"refreshRateLimit":9})", 60);  // one digit to two
  FOC_CHECK(wider.was == 9U && wider.json == R"({"refreshRateLimit":60})");
  const Raised spaced = raise("{ \"refreshRateLimit\" :\t24 ,\n \"a\":1}", 30);
  FOC_CHECK(spaced.was == 24U && spaced.json == "{ \"refreshRateLimit\" :\t30 ,\n \"a\":1}");
}

FOC_TEST(a_limit_at_or_above_the_cast_is_left_as_it_is) {
  constexpr std::string_view kSixty = R"({"schemaVersion":3,"refreshRateLimit":60})";
  FOC_CHECK(!raise(kSixty, 60).was.has_value() && raise(kSixty, 60).json == kSixty);
  FOC_CHECK(!raise(kSixty, 30).was.has_value() && raise(kSixty, 30).json == kSixty);
  FOC_CHECK(!raise(R"({"refreshRateLimit":144})", 60).was.has_value());
}

FOC_TEST(only_a_top_level_key_with_a_whole_number_is_changed) {
  for (const std::string_view json :
       {R"({"config":{"refreshRateLimit":30}})",                        // nested only
        R"({"name":"refreshRateLimit","other":30})",                    // a value, not a key
        R"({"refreshRateLimit":30.5})", R"({"refreshRateLimit":3e1})",  // not whole
        R"({"refreshRateLimit":"30"})", R"({"refreshRateLimit":true})", R"({"refreshRateLimit":-1})",
        R"({"refreshRateLimit":1234567890})",  // past 32 bits' reach
        R"({"refreshRateLimit":30)", R"({"refreshRateLimit)", "", "not json"}) {
    const Raised raised = raise(json, 60);
    FOC_CHECK(!raised.was.has_value() && raised.json == json);
  }
  // A quote inside a string, escaped, does not end it: the real key after it is found.
  const Raised escaped = raise(R"({"a":"x\"refreshRateLimit\":1","refreshRateLimit":30})", 60);
  FOC_CHECK(escaped.was == 30U && escaped.json == R"({"a":"x\"refreshRateLimit\":1","refreshRateLimit":60})");
  // In an array of the top level: not a key of the object.
  FOC_CHECK(!raise(R"({"list":[{"refreshRateLimit":30}]})", 60).was.has_value());
}

}  // namespace
