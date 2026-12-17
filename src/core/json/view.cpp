#include "core/json/view.h"

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string_view>
#include <system_error>

namespace foc::json {
namespace {

[[nodiscard]] constexpr bool is_space(char letter) noexcept {
  return letter == ' ' || letter == '\t' || letter == '\n' || letter == '\r';
}

// `text` from its first byte that is not whitespace.
[[nodiscard]] std::string_view trimmed(std::string_view text) noexcept {
  std::size_t at = 0;
  while (at < text.size() && is_space(text[at])) {
    ++at;
  }
  return text.substr(at);
}

// A scalar ends where a separator, a closing bracket, whitespace or the text does.
[[nodiscard]] bool ends_at(std::string_view text, std::size_t length) noexcept {
  if (length >= text.size()) {
    return true;
  }
  const char next = text[length];
  return is_space(next) || next == ',' || next == ']' || next == '}' || next == ':';
}

// The string at the start of `text`: its length with both quotes, and whether it holds
// escapes; none if it is not a whole string (unterminated, or a raw control character).
struct StringToken {
  std::size_t length = 0;
  bool escaped = false;
};
[[nodiscard]] std::optional<StringToken> string_token(std::string_view text) noexcept {
  if (text.empty() || text.front() != '"') {
    return std::nullopt;
  }
  bool escaped = false;
  for (std::size_t at = 1; at < text.size(); ++at) {
    const char letter = text[at];
    if (letter == '"') {
      return StringToken{.length = at + 1, .escaped = escaped};
    }
    if (letter == '\\') {
      escaped = true;
      ++at;  // the escaped byte (checked when the string is read)
    } else if (static_cast<unsigned char>(letter) < static_cast<unsigned char>(' ')) {
      return std::nullopt;
    }
  }
  return std::nullopt;
}

// The length of the number at the start of `text` (RFC 8259's grammar); 0 if none.
[[nodiscard]] std::size_t number_length(std::string_view text) noexcept {
  std::size_t at = 0;
  const auto is = [&text, &at](char letter) noexcept { return at < text.size() && text[at] == letter; };
  const auto digits = [&text, &at]() noexcept {
    std::size_t count = 0;
    while (at < text.size() && text[at] >= '0' && text[at] <= '9') {
      ++at;
      ++count;
    }
    return count;
  };
  if (is('-')) {
    ++at;
  }
  if (is('0')) {
    ++at;
  } else if (digits() == 0) {
    return 0;
  }
  if (is('.')) {
    ++at;
    if (digits() == 0) {
      return 0;
    }
  }
  if (is('e') || is('E')) {
    ++at;
    if (is('+') || is('-')) {
      ++at;
    }
    if (digits() == 0) {
      return 0;
    }
  }
  return ends_at(text, at) ? at : 0;
}

// The length of the literal (true, false, null) or number at the start of `text`; 0 if
// none.
[[nodiscard]] std::size_t scalar_length(std::string_view text) noexcept {
  for (const std::string_view literal :
       {std::string_view("true"), std::string_view("false"), std::string_view("null")}) {
    if (text.starts_with(literal)) {
      return ends_at(text, literal.size()) ? literal.size() : 0;
    }
  }
  return number_length(text);
}

// The length of the object or array at the start of `text`; 0 if it is not whole, or it
// nests deeper than kViewDepth. Its brackets and strings are checked, not the rest of its
// grammar: that is whoever reads into it's (a value skipped is not looked at further).
[[nodiscard]] std::size_t nested_length(std::string_view text) noexcept {
  std::array<char, kViewDepth> closers{};
  std::size_t depth = 0;
  std::size_t at = 0;
  while (at < text.size()) {
    const char letter = text[at];
    if (letter == '{' || letter == '[') {
      if (depth == closers.size()) {
        return 0;
      }
      closers.at(depth++) = letter == '{' ? '}' : ']';
      ++at;
    } else if (letter == '}' || letter == ']') {
      if (depth == 0 || closers.at(depth - 1) != letter) {
        return 0;
      }
      ++at;
      if (--depth == 0) {
        return at;
      }
    } else if (letter == '"') {
      const std::optional<StringToken> token = string_token(text.substr(at));
      if (!token) {
        return 0;
      }
      at += token->length;
    } else {
      ++at;
    }
  }
  return 0;  // not closed
}

// The length of the whole value at the start of `text`; 0 if there is none whole.
[[nodiscard]] std::size_t value_length(std::string_view text) noexcept {
  if (text.empty()) {
    return 0;
  }
  if (text.front() == '"') {
    const std::optional<StringToken> token = string_token(text);
    return token ? token->length : 0;
  }
  if (text.front() != '{' && text.front() != '[') {
    return scalar_length(text);
  }
  return nested_length(text);
}

constexpr unsigned kHexBase = 16;
constexpr std::size_t kHexDigits = 4;
constexpr char32_t kHighSurrogateFirst = 0xD800;
constexpr char32_t kLowSurrogateFirst = 0xDC00;
constexpr char32_t kLowSurrogateLast = 0xDFFF;
constexpr char32_t kSupplementaryBase = 0x10000;
constexpr unsigned kSurrogateShift = 10;

// One character of a string's text, as UTF-8.
struct Decoded {
  std::array<char, 4> bytes{};
  std::size_t count = 0;
  std::size_t next = 0;  // where the character after it begins

  [[nodiscard]] std::string_view view() const noexcept { return {bytes.data(), count}; }
};

[[nodiscard]] Decoded utf8_of(char32_t code_point, std::size_t next) noexcept {
  constexpr char32_t kOneByteMax = 0x7F;
  constexpr char32_t kTwoByteMax = 0x7FF;
  constexpr char32_t kThreeByteMax = 0xFFFF;
  constexpr char32_t kContinuationMask = 0x3F;
  constexpr char32_t kContinuationTag = 0x80;
  constexpr char32_t kTwoByteLead = 0xC0;
  constexpr char32_t kThreeByteLead = 0xE0;
  constexpr char32_t kFourByteLead = 0xF0;
  constexpr unsigned kSix = 6;
  Decoded out{.next = next};
  const auto emit = [&out](char32_t unit) noexcept {
    out.bytes.at(out.count++) = static_cast<char>(static_cast<unsigned char>(unit));
  };
  const auto continuation = [&](unsigned shift) noexcept {
    emit(kContinuationTag | ((code_point >> shift) & kContinuationMask));
  };
  if (code_point <= kOneByteMax) {
    emit(code_point);
  } else if (code_point <= kTwoByteMax) {
    emit(kTwoByteLead | (code_point >> kSix));
    continuation(0);
  } else if (code_point <= kThreeByteMax) {
    emit(kThreeByteLead | (code_point >> (2 * kSix)));
    continuation(kSix);
    continuation(0);
  } else {
    emit(kFourByteLead | (code_point >> (3 * kSix)));
    continuation(2 * kSix);
    continuation(kSix);
    continuation(0);
  }
  return out;
}

[[nodiscard]] std::optional<char32_t> hex4(std::string_view raw, std::size_t at) noexcept {
  if (raw.size() < at + kHexDigits) {
    return std::nullopt;
  }
  const std::string_view digits = raw.substr(at, kHexDigits);
  unsigned value = 0;
  const char* const first = digits.data();
  const char* const last = first + digits.size();  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  const auto [end, error] = std::from_chars(first, last, value, static_cast<int>(kHexBase));
  if (error != std::errc{} || end != last) {
    return std::nullopt;
  }
  return static_cast<char32_t>(value);
}

// The escape at `at` (just after its backslash), as json.cpp reads it; none if not valid.
[[nodiscard]] std::optional<Decoded> escape_at(std::string_view raw, std::size_t at) noexcept {
  if (at >= raw.size()) {
    return std::nullopt;
  }
  const char escaped = raw[at];
  const auto one = [at](char letter) noexcept {
    Decoded out{.count = 1, .next = at + 1};
    out.bytes.front() = letter;
    return out;
  };
  switch (escaped) {
    case '"':
    case '\\':
    case '/':
      return one(escaped);
    case 'b':
      return one('\b');
    case 'f':
      return one('\f');
    case 'n':
      return one('\n');
    case 'r':
      return one('\r');
    case 't':
      return one('\t');
    case 'u':
      break;
    default:
      return std::nullopt;
  }
  const std::optional<char32_t> first = hex4(raw, at + 1);
  if (!first || (*first >= kLowSurrogateFirst && *first <= kLowSurrogateLast)) {
    return std::nullopt;  // (a lone low surrogate)
  }
  std::size_t next = at + 1 + kHexDigits;
  char32_t code_point = *first;
  if (code_point >= kHighSurrogateFirst && code_point < kLowSurrogateFirst) {
    if (raw.substr(next, 2) != "\\u") {
      return std::nullopt;
    }
    const std::optional<char32_t> second = hex4(raw, next + 2);
    if (!second || *second < kLowSurrogateFirst || *second > kLowSurrogateLast) {
      return std::nullopt;
    }
    code_point = kSupplementaryBase + ((code_point - kHighSurrogateFirst) << kSurrogateShift) +
                 (*second - kLowSurrogateFirst);
    next += 2 + kHexDigits;
  }
  return utf8_of(code_point, next);
}

// The character of a string's raw text (between its quotes) at `at`; none if its escape
// is not valid.
[[nodiscard]] std::optional<Decoded> character_at(std::string_view raw, std::size_t at) noexcept {
  if (raw[at] == '\\') {
    return escape_at(raw, at + 1);
  }
  Decoded out{.count = 1, .next = at + 1};
  out.bytes.front() = raw[at];
  return out;
}

}  // namespace

View View::of(std::string_view text) noexcept {
  return View(trimmed(text));
}

View::Kind View::kind() const noexcept {
  if (rest_.empty()) {
    return Kind::Absent;
  }
  switch (rest_.front()) {
    case '{':
      return Kind::Object;
    case '[':
      return Kind::Array;
    case '"':
      return Kind::String;
    case 't':
    case 'f':
      return scalar_length(rest_) != 0 ? Kind::Bool : Kind::Absent;
    case 'n':
      return scalar_length(rest_) != 0 ? Kind::Null : Kind::Absent;
    default:
      return number_length(rest_) != 0 ? Kind::Number : Kind::Absent;
  }
}

bool View::whole() const noexcept {
  const std::size_t length = value_length(rest_);
  return length != 0 && trimmed(rest_.substr(length)).empty();
}

View View::operator[](std::string_view key) const noexcept {
  if (rest_.empty() || rest_.front() != '{') {
    return {};
  }
  std::string_view at = trimmed(rest_.substr(1));
  if (!at.empty() && at.front() == '}') {
    return {};
  }
  while (true) {
    const std::optional<StringToken> name = string_token(at);
    if (!name) {
      return {};
    }
    const bool match = name->escaped ? View(at).is(key) : at.substr(1, name->length - 2) == key;
    at = trimmed(at.substr(name->length));
    if (at.empty() || at.front() != ':') {
      return {};
    }
    at = trimmed(at.substr(1));
    if (match) {
      return View(at);
    }
    const std::size_t length = value_length(at);
    if (length == 0) {
      return {};
    }
    at = trimmed(at.substr(length));
    if (at.empty() || at.front() != ',') {
      return {};  // (the object's end, or not JSON)
    }
    at = trimmed(at.substr(1));
  }
}

std::optional<bool> View::boolean() const noexcept {
  if (kind() != Kind::Bool) {
    return std::nullopt;
  }
  return rest_.front() == 't';
}

std::optional<double> View::number() const noexcept {
  const std::size_t length = number_length(rest_);
  if (length == 0) {
    return std::nullopt;
  }
  double value = 0.0;
  const char* const first = rest_.data();
  const char* const last = first + length;  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  const auto [end, error] = std::from_chars(first, last, value);
  if (error != std::errc{} || end != last) {
    return std::nullopt;
  }
  return value;
}

std::optional<std::int64_t> View::integer() const noexcept {
  // Doubles represent every integer up to 2^53 exactly (as json.h's as_integer).
  constexpr double kMaxExact = 9007199254740992.0;
  const std::optional<double> value = number();
  if (!value || !std::isfinite(*value) || std::trunc(*value) != *value || std::fabs(*value) > kMaxExact) {
    return std::nullopt;
  }
  return static_cast<std::int64_t>(*value);
}

std::optional<std::string_view> View::plain() const noexcept {
  const std::optional<StringToken> token = string_token(rest_);
  if (!token || token->escaped) {
    return std::nullopt;
  }
  return rest_.substr(1, token->length - 2);
}

std::optional<std::string_view> View::text(Unescaped& room) const {
  const std::optional<StringToken> token = string_token(rest_);
  if (!token) {
    return std::nullopt;
  }
  const std::string_view raw = rest_.substr(1, token->length - 2);
  if (!token->escaped) {
    return raw;
  }
  for (std::size_t at = 0; at < raw.size();) {
    const std::optional<Decoded> character = character_at(raw, at);
    if (!character) {
      return std::nullopt;
    }
    room.add(character->view());
    at = character->next;
  }
  return room.view();
}

bool View::is(std::string_view expected) const noexcept {
  const std::optional<StringToken> token = string_token(rest_);
  if (!token) {
    return false;
  }
  const std::string_view raw = rest_.substr(1, token->length - 2);
  if (!token->escaped) {
    return raw == expected;
  }
  std::size_t matched = 0;
  for (std::size_t at = 0; at < raw.size();) {
    const std::optional<Decoded> character = character_at(raw, at);
    if (!character || !expected.substr(matched).starts_with(character->view())) {
      return false;
    }
    matched += character->count;
    at = character->next;
  }
  return matched == expected.size();
}

View::Items View::items() const noexcept {
  if (rest_.empty() || rest_.front() != '[') {
    return Items({});
  }
  const std::string_view first = trimmed(rest_.substr(1));
  if (first.empty() || first.front() == ']') {
    return Items({});
  }
  return Items(first);
}

View::Items::Iterator& View::Items::Iterator::operator++() noexcept {
  const std::size_t length = value_length(at_);
  std::string_view next = length == 0 ? std::string_view() : trimmed(at_.substr(length));
  if (next.empty() || next.front() != ',') {
    at_ = {};  // the array's end (or not JSON)
    return *this;
  }
  next = trimmed(next.substr(1));
  at_ = next.empty() || next.front() == ']' ? std::string_view() : next;
  return *this;
}

}  // namespace foc::json
