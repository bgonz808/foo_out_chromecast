// Minimal JSON document model, parser and serializer (RFC 8259).
//
// The Cast protocol's payloads are small JSON objects. This covers exactly what is
// needed to build and inspect them; it is not a general-purpose library. Parsing
// untrusted network input is bounded in nesting depth and never throws on malformed
// text (it returns std::nullopt).
#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "attributes.h"

namespace foc::json {

class Value;
struct Member;

// The tree's strings and lists are std::pmr: from the default heap, unless parse() is given
// an arena - a received message's tree then costs no allocation at all (cast_session.cpp).
// A copy of a value is on the default heap again; a value moved out of an arena's tree
// keeps pointing into it, and must not outlive the arena.
using String = std::pmr::string;
using Array = std::pmr::vector<Value>;
// Insertion-ordered; lookups are linear, which is right for a handful of keys.
using Object = std::pmr::vector<Member>;

class Value {
 public:
  using Storage = std::variant<std::nullptr_t, bool, double, String, Array, Object>;

  // Constructors and destructor are defined in json.cpp: Array and Object hold
  // Value/Member, which are incomplete types inside this class body.
  Value() noexcept;
  explicit Value(std::nullptr_t) noexcept;
  explicit Value(bool value) noexcept;
  explicit Value(double value) noexcept;
  template <std::integral Int>
    requires(!std::same_as<Int, bool>)
  explicit Value(Int value) noexcept : Value(static_cast<double>(value)) {}
  explicit Value(String value) noexcept;
  explicit Value(std::string_view value);
  explicit Value(const char* value);
  explicit Value(Array value) noexcept;
  explicit Value(Object value) noexcept;
  ~Value();
  Value(const Value& other);
  Value& operator=(const Value& other);
  Value(Value&& other) noexcept;
  // Not noexcept: a tree moved over one whose memory is another's is copied into it (std::pmr),
  // so nothing is left pointing into an arena that is gone; it throws only out of memory.
  // NOLINTNEXTLINE(cppcoreguidelines-noexcept-move-operations,performance-noexcept-move-constructor)
  Value& operator=(Value&& other);

  [[nodiscard]] bool is_null() const noexcept { return std::holds_alternative<std::nullptr_t>(storage_); }
  [[nodiscard]] bool is_object() const noexcept { return std::holds_alternative<Object>(storage_); }
  [[nodiscard]] bool is_array() const noexcept { return std::holds_alternative<Array>(storage_); }

  [[nodiscard]] std::optional<bool> as_bool() const noexcept;
  [[nodiscard]] std::optional<double> as_number() const noexcept;
  // Number that is integral and exactly representable; nullopt otherwise.
  [[nodiscard]] std::optional<std::int64_t> as_integer() const noexcept;
  [[nodiscard]] std::optional<std::string_view> as_string() const noexcept;
  [[nodiscard]] const Array* as_array() const noexcept;
  [[nodiscard]] const Object* as_object() const noexcept;

  // Object member lookup; nullptr if this is not an object or the key is absent.
  [[nodiscard]] const Value* find(std::string_view key) const noexcept;

  // Convenience: typed member lookup on an object.
  [[nodiscard]] std::optional<std::string_view> string_at(std::string_view key) const noexcept;
  [[nodiscard]] std::optional<double> number_at(std::string_view key) const noexcept;
  [[nodiscard]] std::optional<std::int64_t> integer_at(std::string_view key) const noexcept;
  [[nodiscard]] std::optional<bool> bool_at(std::string_view key) const noexcept;

  [[nodiscard]] const Storage& storage() const noexcept FOC_LIFETIMEBOUND { return storage_; }

 private:
  Storage storage_;
};

// (Its move assignment may copy, as Value's: see there.)
struct Member {  // NOLINT(bugprone-exception-escape)
  String key;
  Value value;
};

// Fluent construction of an object value:
//   ObjectBuilder().add("type", "PING").add("requestId", 7).build()
class ObjectBuilder {
 public:
  ObjectBuilder& add(std::string_view key, Value value) FOC_LIFETIMEBOUND;
  ObjectBuilder& add(std::string_view key, std::string_view value) FOC_LIFETIMEBOUND {
    return add(key, Value(value));
  }
  ObjectBuilder& add(std::string_view key, const char* value) FOC_LIFETIMEBOUND {
    return add(key, Value(value));
  }
  ObjectBuilder& add(std::string_view key, bool value) FOC_LIFETIMEBOUND { return add(key, Value(value)); }
  ObjectBuilder& add(std::string_view key, double value) FOC_LIFETIMEBOUND { return add(key, Value(value)); }
  template <std::integral Int>
    requires(!std::same_as<Int, bool>)
  ObjectBuilder& add(std::string_view key, Int value) FOC_LIFETIMEBOUND {
    return add(key, Value(value));
  }

  [[nodiscard]] Value build();

 private:
  Object members_;
};

inline constexpr std::size_t kMaxDepth = 32;

// Parses a complete JSON text. Returns nullopt on any syntax error, on trailing
// non-whitespace, or when nesting exceeds kMaxDepth. The tree's memory comes from
// `memory` (see String).
[[nodiscard]] std::optional<Value> parse(std::string_view text,
                                         std::pmr::memory_resource* memory = std::pmr::get_default_resource());

// Compact serialization (no insignificant whitespace). Non-finite numbers, which
// JSON cannot represent, are written as null.
[[nodiscard]] std::string serialize(const Value& value);

}  // namespace foc::json
