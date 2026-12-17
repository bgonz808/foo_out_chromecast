#include "json.h"

#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <system_error>
#include <utility>

namespace foc::json {

// All defined here, where Member is complete (see the note in the class).
Value::Value() noexcept : storage_(nullptr) {}
Value::Value(std::nullptr_t /*unused*/) noexcept : storage_(nullptr) {}
Value::Value(bool value) noexcept : storage_(value) {}
Value::Value(double value) noexcept : storage_(value) {}
Value::Value(String value) noexcept : storage_(std::move(value)) {}
Value::Value(std::string_view value) : storage_(String(value)) {}
Value::Value(const char* value) : storage_(String(value)) {}
Value::Value(Array value) noexcept : storage_(std::move(value)) {}
Value::Value(Object value) noexcept : storage_(std::move(value)) {}
Value::~Value() = default;
Value::Value(const Value& other) = default;
Value& Value::operator=(const Value& other) = default;
Value::Value(Value&& other) noexcept = default;
// NOLINTNEXTLINE(cppcoreguidelines-noexcept-move-operations,performance-noexcept-move-constructor,bugprone-exception-escape): see json.h
Value& Value::operator=(Value&& other) = default;

std::optional<bool> Value::as_bool() const noexcept {
  if (const bool* value = std::get_if<bool>(&storage_)) {
    return *value;
  }
  return std::nullopt;
}

std::optional<double> Value::as_number() const noexcept {
  if (const double* value = std::get_if<double>(&storage_)) {
    return *value;
  }
  return std::nullopt;
}

std::optional<std::int64_t> Value::as_integer() const noexcept {
  // Doubles represent every integer up to 2^53 exactly.
  constexpr double kMaxExact = 9007199254740992.0;
  const std::optional<double> number = as_number();
  if (!number || !std::isfinite(*number) || std::trunc(*number) != *number ||
      std::fabs(*number) > kMaxExact) {
    return std::nullopt;
  }
  return static_cast<std::int64_t>(*number);
}

std::optional<std::string_view> Value::as_string() const noexcept {
  if (const String* value = std::get_if<String>(&storage_)) {
    return std::string_view(*value);
  }
  return std::nullopt;
}

const Array* Value::as_array() const noexcept {
  return std::get_if<Array>(&storage_);
}

const Object* Value::as_object() const noexcept {
  return std::get_if<Object>(&storage_);
}

const Value* Value::find(std::string_view key) const noexcept {
  const Object* object = as_object();
  if (object == nullptr) {
    return nullptr;
  }
  for (const Member& member : *object) {
    if (member.key == key) {
      return &member.value;
    }
  }
  return nullptr;
}

std::optional<std::string_view> Value::string_at(std::string_view key) const noexcept {
  const Value* value = find(key);
  return value != nullptr ? value->as_string() : std::nullopt;
}

std::optional<double> Value::number_at(std::string_view key) const noexcept {
  const Value* value = find(key);
  return value != nullptr ? value->as_number() : std::nullopt;
}

std::optional<std::int64_t> Value::integer_at(std::string_view key) const noexcept {
  const Value* value = find(key);
  return value != nullptr ? value->as_integer() : std::nullopt;
}

std::optional<bool> Value::bool_at(std::string_view key) const noexcept {
  const Value* value = find(key);
  return value != nullptr ? value->as_bool() : std::nullopt;
}

ObjectBuilder& ObjectBuilder::add(std::string_view key, Value value) {
  members_.push_back(Member{.key = String(key), .value = std::move(value)});
  return *this;
}

Value ObjectBuilder::build() {
  return Value(std::exchange(members_, {}));
}

namespace {

constexpr unsigned kHexBase = 16;
constexpr char32_t kHighSurrogateFirst = 0xD800;
constexpr char32_t kLowSurrogateFirst = 0xDC00;
constexpr char32_t kLowSurrogateLast = 0xDFFF;
constexpr char32_t kSupplementaryBase = 0x10000;
constexpr unsigned kSurrogateShift = 10;

void append_utf8(String& out, char32_t code_point) {
  constexpr char32_t kOneByteMax = 0x7F;
  constexpr char32_t kTwoByteMax = 0x7FF;
  constexpr char32_t kThreeByteMax = 0xFFFF;
  constexpr char32_t kContinuationMask = 0x3F;
  constexpr char32_t kContinuationTag = 0x80;
  constexpr char32_t kTwoByteLead = 0xC0;
  constexpr char32_t kThreeByteLead = 0xE0;
  constexpr char32_t kFourByteLead = 0xF0;
  constexpr unsigned kSix = 6;
  const auto emit = [&out](char32_t unit) {
    out.push_back(static_cast<char>(static_cast<unsigned char>(unit)));
  };
  const auto continuation = [&](unsigned shift) {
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
}

class Parser {
 public:
  Parser(std::string_view text FOC_LIFETIMEBOUND,
         std::pmr::memory_resource* memory FOC_LIFETIMEBOUND) noexcept
      : text_(text), memory_(memory) {}

  std::optional<Value> parse_document() {
    std::optional<Value> value = parse_value(0);
    if (!value) {
      return std::nullopt;
    }
    skip_whitespace();
    if (pos_ != text_.size()) {
      return std::nullopt;
    }
    return value;
  }

 private:
  [[nodiscard]] bool at_end() const noexcept { return pos_ >= text_.size(); }
  [[nodiscard]] char peek() const noexcept { return at_end() ? '\0' : text_[pos_]; }

  void skip_whitespace() noexcept {
    while (!at_end()) {
      const char ch = text_[pos_];
      if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r') {
        break;
      }
      ++pos_;
    }
  }

  bool consume(char expected) noexcept {
    if (peek() != expected || at_end()) {
      return false;
    }
    ++pos_;
    return true;
  }

  bool consume_literal(std::string_view literal) noexcept {
    if (text_.substr(pos_, literal.size()) != literal) {
      return false;
    }
    pos_ += literal.size();
    return true;
  }

  std::optional<Value> parse_value(std::size_t depth) {
    if (depth > kMaxDepth) {
      return std::nullopt;
    }
    skip_whitespace();
    switch (peek()) {
      case '{':
        return parse_object(depth);
      case '[':
        return parse_array(depth);
      case '"': {
        std::optional<String> text = parse_string();
        return text ? std::optional<Value>(Value(std::move(*text))) : std::nullopt;
      }
      case 't':
        return consume_literal("true") ? std::optional<Value>(Value(true)) : std::nullopt;
      case 'f':
        return consume_literal("false") ? std::optional<Value>(Value(false)) : std::nullopt;
      case 'n':
        return consume_literal("null") ? std::optional<Value>(Value(nullptr)) : std::nullopt;
      default:
        return parse_number();
    }
  }

  std::optional<Value> parse_object(std::size_t depth) {
    ++pos_;  // '{'
    Object members(memory_);
    skip_whitespace();
    if (consume('}')) {
      return Value(std::move(members));
    }
    while (true) {
      skip_whitespace();
      std::optional<String> key = parse_string();
      if (!key) {
        return std::nullopt;
      }
      skip_whitespace();
      if (!consume(':')) {
        return std::nullopt;
      }
      std::optional<Value> value = parse_value(depth + 1);
      if (!value) {
        return std::nullopt;
      }
      members.push_back(Member{.key = std::move(*key), .value = std::move(*value)});
      skip_whitespace();
      if (consume('}')) {
        return Value(std::move(members));
      }
      if (!consume(',')) {
        return std::nullopt;
      }
    }
  }

  std::optional<Value> parse_array(std::size_t depth) {
    ++pos_;  // '['
    Array elements(memory_);
    skip_whitespace();
    if (consume(']')) {
      return Value(std::move(elements));
    }
    while (true) {
      std::optional<Value> value = parse_value(depth + 1);
      if (!value) {
        return std::nullopt;
      }
      elements.push_back(std::move(*value));
      skip_whitespace();
      if (consume(']')) {
        return Value(std::move(elements));
      }
      if (!consume(',')) {
        return std::nullopt;
      }
    }
  }

  std::optional<char32_t> parse_hex4() noexcept {
    if (text_.size() - pos_ < 4) {
      return std::nullopt;
    }
    const std::string_view digits = text_.substr(pos_, 4);
    unsigned value = 0;
    const char* const first = digits.data();
    const char* const last =
        first + digits.size();  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    const auto [end, error] = std::from_chars(first, last, value, static_cast<int>(kHexBase));
    if (error != std::errc{} || end != last) {
      return std::nullopt;
    }
    pos_ += 4;
    return static_cast<char32_t>(value);
  }

  // Handles the part of an escape sequence after "\u", including surrogate pairs.
  bool parse_unicode_escape(String& out) {
    const std::optional<char32_t> first = parse_hex4();
    if (!first) {
      return false;
    }
    char32_t code_point = *first;
    if (code_point >= kLowSurrogateFirst && code_point <= kLowSurrogateLast) {
      return false;  // lone low surrogate
    }
    if (code_point >= kHighSurrogateFirst && code_point < kLowSurrogateFirst) {
      if (!consume_literal("\\u")) {
        return false;
      }
      const std::optional<char32_t> second = parse_hex4();
      if (!second || *second < kLowSurrogateFirst || *second > kLowSurrogateLast) {
        return false;
      }
      code_point = kSupplementaryBase + ((code_point - kHighSurrogateFirst) << kSurrogateShift) +
                   (*second - kLowSurrogateFirst);
    }
    append_utf8(out, code_point);
    return true;
  }

  bool parse_escape(String& out) {
    if (at_end()) {
      return false;
    }
    const char escaped = text_[pos_++];
    switch (escaped) {
      case '"':
      case '\\':
      case '/':
        out.push_back(escaped);
        return true;
      case 'b':
        out.push_back('\b');
        return true;
      case 'f':
        out.push_back('\f');
        return true;
      case 'n':
        out.push_back('\n');
        return true;
      case 'r':
        out.push_back('\r');
        return true;
      case 't':
        out.push_back('\t');
        return true;
      case 'u':
        return parse_unicode_escape(out);
      default:
        return false;
    }
  }

  std::optional<String> parse_string() {
    if (!consume('"')) {
      return std::nullopt;
    }
    String out(memory_);
    while (!at_end()) {
      const char ch = text_[pos_++];
      if (ch == '"') {
        return out;
      }
      if (ch == '\\') {
        if (!parse_escape(out)) {
          return std::nullopt;
        }
      } else if (static_cast<unsigned char>(ch) < ' ') {
        return std::nullopt;  // unescaped control character
      } else {
        out.push_back(ch);
      }
    }
    return std::nullopt;  // unterminated
  }

  // Validates the RFC 8259 number grammar, then converts.
  std::optional<Value> parse_number() noexcept {
    const std::size_t start = pos_;
    const auto digits = [this]() noexcept {
      std::size_t count = 0;
      while (!at_end() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        ++pos_;
        ++count;
      }
      return count;
    };
    (void)consume('-');
    if (peek() == '0') {
      ++pos_;
    } else if (digits() == 0) {
      return std::nullopt;
    }
    if (consume('.') && digits() == 0) {
      return std::nullopt;
    }
    if (peek() == 'e' || peek() == 'E') {
      ++pos_;
      if (peek() == '+' || peek() == '-') {
        ++pos_;
      }
      if (digits() == 0) {
        return std::nullopt;
      }
    }
    const std::string_view token = text_.substr(start, pos_ - start);
    double number = 0.0;
    const char* const first = token.data();
    const char* const last = first + token.size();  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    const auto [end, error] = std::from_chars(first, last, number);
    if (error != std::errc{} || end != last) {
      return std::nullopt;
    }
    return Value(number);
  }

  std::string_view text_;
  std::pmr::memory_resource* memory_;  // where the tree's strings and lists go
  std::size_t pos_ = 0;
};

void write_string(std::string& out, std::string_view text) {
  constexpr std::string_view kHexDigits = "0123456789abcdef";
  constexpr unsigned kNibbleMask = 0xF;
  out.push_back('"');
  for (const char ch : text) {
    switch (ch) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default: {
        const unsigned code = static_cast<unsigned char>(ch);
        if (code < ' ') {
          out += "\\u00";
          out.push_back(kHexDigits[(code >> 4U) & kNibbleMask]);
          out.push_back(kHexDigits[code & kNibbleMask]);
        } else {
          out.push_back(ch);
        }
        break;
      }
    }
  }
  out.push_back('"');
}

void write_number(std::string& out, double number) {
  if (!std::isfinite(number)) {
    out += "null";
    return;
  }
  // Enough for the shortest round-trip form of any double or 64-bit integer.
  std::array<char, 32> buffer{};
  char* const first = buffer.data();
  char* const last = first + buffer.size();  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  constexpr double kMaxExact = 9007199254740992.0;
  std::to_chars_result result{};
  if (std::trunc(number) == number && std::fabs(number) <= kMaxExact) {
    result = std::to_chars(first, last, static_cast<std::int64_t>(number));
  } else {
    result = std::to_chars(first, last, number);
  }
  if (result.ec == std::errc{}) {
    out.append(first, result.ptr);
  } else {
    out += "null";
  }
}

void write_value(std::string& out, const Value& value);

void write_array(std::string& out, const Array& elements) {
  out.push_back('[');
  bool first = true;
  for (const Value& element : elements) {
    if (!std::exchange(first, false)) {
      out.push_back(',');
    }
    write_value(out, element);
  }
  out.push_back(']');
}

void write_object(std::string& out, const Object& members) {
  out.push_back('{');
  bool first = true;
  for (const Member& member : members) {
    if (!std::exchange(first, false)) {
      out.push_back(',');
    }
    write_string(out, member.key);
    out.push_back(':');
    write_value(out, member.value);
  }
  out.push_back('}');
}

// Recursion depth is bounded by the document's own nesting: parsed documents are
// capped at kMaxDepth, and locally built ones are shallow by construction.
void write_value(std::string& out, const Value& value) {
  struct Visitor {
    std::string* out;
    void operator()(std::nullptr_t /*unused*/) const { *out += "null"; }
    void operator()(bool boolean) const { *out += boolean ? "true" : "false"; }
    void operator()(double number) const { write_number(*out, number); }
    void operator()(const String& text) const { write_string(*out, text); }
    void operator()(const Array& elements) const { write_array(*out, elements); }
    void operator()(const Object& members) const { write_object(*out, members); }
  };
  std::visit(Visitor{.out = &out}, value.storage());
}

}  // namespace

std::optional<Value> parse(std::string_view text, std::pmr::memory_resource* memory) {
  return Parser(text, memory).parse_document();
}

std::string serialize(const Value& value) {
  std::string out;
  write_value(out, value);
  return out;
}

}  // namespace foc::json
