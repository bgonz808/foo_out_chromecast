// JSON read in place: a View is a value inside the text, and reading it copies and
// allocates nothing, whatever the text (the user, 2026-12-06: "a reusable primitive for
// many of our JSON usages ... any JSON breaking the expected fields/values is the only
// delta in cycles, not allocs").
//
// The device's statuses come several a second, and of each we read a handful of fields:
// a tree of the whole (json.h, ~40 strings) was parsed into an arena for that. A View
// finds a member by walking its object, and what is not asked for is skipped, not built.
// Only the way to what is read is looked at: text that is not JSON there reads as absent
// (every step checks the bytes it walks, never past the text's end, never deeper than
// kViewDepth); text that is not JSON elsewhere is not looked at.
#pragma once

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string_view>

#include "core/attributes.h"
#include "core/text/fixed_text.h"

namespace foc::json {

// Room on the stack for a string's text when it holds escapes (most do not: types, ids,
// addresses); one longer is on the heap whole, as FixedText's.
using Unescaped = FixedText<256>;

// Values nested deeper than this read as absent.
inline constexpr std::size_t kViewDepth = 32;

class View {
 public:
  enum class Kind : std::uint8_t { Absent, Null, Bool, Number, String, Array, Object };

  View() noexcept = default;
  // The value the text holds (absent if it does not begin with one).
  // (It reads `text`, which must outlive it and what is read through it.)
  [[nodiscard]] static View of(std::string_view text) noexcept;

  [[nodiscard]] Kind kind() const noexcept;
  // Whether this value is all that is left of the text (whitespace aside), its brackets and
  // strings matched - asked of a whole message (View::of) before it is read: the tree's
  // parse turned away a message that was not JSON, and so does this, in one pass that
  // allocates nothing (the rest of the grammar is checked where a value is read).
  [[nodiscard]] bool whole() const noexcept;
  [[nodiscard]] bool absent() const noexcept { return kind() == Kind::Absent; }

  // An object's member of that name (the first; absent if none, or not an object).
  [[nodiscard]] View operator[](std::string_view key) const noexcept;

  [[nodiscard]] std::optional<bool> boolean() const noexcept;
  [[nodiscard]] std::optional<double> number() const noexcept;
  // A number that is whole and exactly a double (as json.h's as_integer).
  [[nodiscard]] std::optional<std::int64_t> integer() const noexcept;
  // A string's text when it holds no escapes: the bytes between its quotes, in the text.
  [[nodiscard]] std::optional<std::string_view> plain() const noexcept;
  // A string's text: plain(), or unescaped into `room`.
  // (Its text is in the document or in `room`: it lives as long as both.)
  [[nodiscard]] std::optional<std::string_view> text(Unescaped& room) const;
  // Whether it is a string that reads `expected` (escapes as what they stand for).
  [[nodiscard]] bool is(std::string_view expected) const noexcept;

  // An array's values in order (none if not an array): for (const View item : list.items()).
  class Items;
  [[nodiscard]] Items items() const noexcept;

  // Where the value begins, to the text's end (empty: absent).
  [[nodiscard]] std::string_view rest() const noexcept { return rest_; }

 private:
  friend class Items;
  explicit View(std::string_view rest FOC_LIFETIMEBOUND) noexcept : rest_(rest) {}

  std::string_view rest_;
};

class View::Items {
 public:
  class Iterator {
   public:
    // (The standard's names for an iterator's types.)
    using iterator_category = std::input_iterator_tag;  // NOLINT(readability-identifier-naming)
    using value_type = View;                            // NOLINT(readability-identifier-naming)
    using difference_type = std::ptrdiff_t;             // NOLINT(readability-identifier-naming)

    Iterator() noexcept = default;
    // (The value is in the document, not in the iterator: it outlives it.)
    // NOLINTNEXTLINE(clang-diagnostic-lifetime-safety-cross-tu-suggestions)
    [[nodiscard]] View operator*() const noexcept { return View(at_); }
    Iterator& operator++() noexcept FOC_LIFETIMEBOUND;
    // NOLINTNEXTLINE(clang-diagnostic-lifetime-safety-cross-tu-suggestions): (as operator*)
    Iterator operator++(int) noexcept {
      Iterator before = *this;
      ++*this;
      return before;
    }
    [[nodiscard]] friend bool operator==(const Iterator& one, const Iterator& other) noexcept {
      return one.at_.data() == other.at_.data() && one.at_.size() == other.at_.size();
    }

   private:
    friend class Items;
    explicit Iterator(std::string_view at FOC_LIFETIMEBOUND) noexcept : at_(at) {}
    std::string_view at_;  // the current value onwards (empty: the end)
  };

  [[nodiscard]] Iterator begin() const noexcept { return Iterator(first_); }
  [[nodiscard]] static Iterator end() noexcept { return {}; }

 private:
  friend class View;
  explicit Items(std::string_view first FOC_LIFETIMEBOUND) noexcept : first_(first) {}
  std::string_view first_;
};

}  // namespace foc::json
