#include "core/json/writer.h"

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>

namespace foc::json {
namespace {

// As json.cpp's write_string.
void write_string(std::string& out, std::string_view text) {
  constexpr std::string_view kHexDigits = "0123456789abcdef";
  constexpr unsigned kNibbleMask = 0xF;
  constexpr unsigned kNibble = 4;
  out.push_back('"');
  for (const char letter : text) {
    switch (letter) {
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
        const unsigned code = static_cast<unsigned char>(letter);
        if (code < ' ') {
          out += "\\u00";
          out.push_back(kHexDigits[(code >> kNibble) & kNibbleMask]);
          out.push_back(kHexDigits[code & kNibbleMask]);
        } else {
          out.push_back(letter);
        }
        break;
      }
    }
  }
  out.push_back('"');
}

// As json.cpp's write_number: a whole number as one, the shortest round trip otherwise,
// null for what JSON cannot say.
void write_number(std::string& out, double number) {
  if (!std::isfinite(number)) {
    out += "null";
    return;
  }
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

}  // namespace

Writer::Writer(std::string& out) noexcept : out_(&out) {
  out_->clear();
}

void Writer::comma() {
  if (depth_ > 0) {
    bool& started = started_.at(depth_ - 1);
    if (started) {
      out_->push_back(',');
    }
    started = true;
  }
}

void Writer::name(std::string_view key) {
  comma();
  if (!key.empty() || (depth_ > 0 && closers_.at(depth_ - 1) == '}')) {
    write_string(*out_, key);
    out_->push_back(':');
  }
}

void Writer::begin(char bracket, std::string_view key) {
  name(key);
  if (depth_ == closers_.size()) {
    too_deep_ = true;
    return;
  }
  out_->push_back(bracket);
  closers_.at(depth_) = bracket == '{' ? '}' : ']';
  started_.at(depth_) = false;
  ++depth_;
}

Writer& Writer::open(std::string_view key) {
  begin('{', key);
  return *this;
}

Writer& Writer::open_list(std::string_view key) {
  begin('[', key);
  return *this;
}

Writer& Writer::close() {
  if (depth_ > 0) {
    --depth_;
    out_->push_back(closers_.at(depth_));
  }
  return *this;
}

Writer& Writer::add(std::string_view key, std::string_view value) {
  name(key);
  write_string(*out_, value);
  return *this;
}

Writer& Writer::add(std::string_view key, bool value) {
  name(key);
  *out_ += value ? "true" : "false";
  return *this;
}

Writer& Writer::add(std::string_view key, double value) {
  name(key);
  write_number(*out_, value);
  return *this;
}

Writer& Writer::item(std::string_view value) {
  comma();
  write_string(*out_, value);
  return *this;
}

Writer& Writer::item(double value) {
  comma();
  write_number(*out_, value);
  return *this;
}

}  // namespace foc::json
