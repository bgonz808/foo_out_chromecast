// JSON written straight into a string the caller keeps: no tree, and nothing allocated
// once the string has the room (its capacity stays from message to message). The bytes
// are json.h's serialize()'s for the same document: the same escapes, the same numbers.
//
//   Writer(out).open().add("type", "SET_VOLUME").add("requestId", 7)
//       .open("volume").add("level", 0.5).close().close();
#pragma once

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "core/attributes.h"
#include "core/json/view.h"

namespace foc::json {

class Writer {
 public:
  // Writes into `out`, emptied first (its capacity kept).
  explicit Writer(std::string& out FOC_LIFETIMEBOUND) noexcept;

  // An object or array begins - in an array, or as a member named `key` - and ends.
  Writer& open(std::string_view key = {}) FOC_LIFETIMEBOUND;
  Writer& open_list(std::string_view key = {}) FOC_LIFETIMEBOUND;
  Writer& close() FOC_LIFETIMEBOUND;

  // A member of the object being written.
  Writer& add(std::string_view key, std::string_view value) FOC_LIFETIMEBOUND;
  Writer& add(std::string_view key, const char* value) FOC_LIFETIMEBOUND {
    return add(key, std::string_view(value));
  }
  Writer& add(std::string_view key, bool value) FOC_LIFETIMEBOUND;
  Writer& add(std::string_view key, double value) FOC_LIFETIMEBOUND;
  template <std::integral Int>
    requires(!std::same_as<Int, bool>)
  Writer& add(std::string_view key, Int value) FOC_LIFETIMEBOUND {
    return add(key, static_cast<double>(value));
  }

  // A value of the array being written.
  Writer& item(std::string_view value) FOC_LIFETIMEBOUND;
  Writer& item(double value) FOC_LIFETIMEBOUND;

  // Whether everything opened was closed and nothing nested deeper than kViewDepth.
  [[nodiscard]] bool whole() const noexcept { return depth_ == 0 && !too_deep_; }

 private:
  void comma();  // between the values of one object or array
  void name(std::string_view key);
  void begin(char bracket, std::string_view key);

  std::string* out_;  // the caller's (never null)
  std::array<char, kViewDepth> closers_{};
  std::array<bool, kViewDepth> started_{};  // a value written at that depth already
  std::size_t depth_ = 0;
  bool too_deep_ = false;
};

}  // namespace foc::json
