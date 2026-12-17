// Text made without asking the heap: formatted into room of its own, on the stack. For
// words that are drawn and forgotten - a page's labels and figures, painted once a second
// and again at every step of a scroll. Each of them made as a std::string was an
// allocation, std::format's often one even for a short result (it reserves by its estimate
// of the arguments): the Video page asked ~450 a painting, ~30,000 a second while scrolled
// (the user, 2026-12-06: "a churn is not good").
//
// Text longer than its room is not cut: it goes on to the heap, whole (spilled()). The
// room is sized for the usual case; a test can ask whether a use spills.
#pragma once

#include <array>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>

#include "core/attributes.h"

namespace foc {

template <std::size_t Room>
class FixedText {
 public:
  FixedText() noexcept = default;
  // Text as it is (a constant, a name).
  // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor,misc-explicit-constructor): taken wherever text is, like std::string_view
  FixedText(std::string_view text) { add(text); }
  // Formatted, as std::format would.
  template <class... Args>
  explicit FixedText(std::format_string<Args...> format, const Args&... args) {
    append(format, args...);
  }

  // More at the end, formatted.
  template <class... Args>
  FixedText& append(std::format_string<Args...> format, const Args&... args) FOC_LIFETIMEBOUND {
    std::vformat_to(Writer{this}, format.get(), std::make_format_args(args...));
    return *this;
  }
  // More at the end, as it is.
  FixedText& add(std::string_view text) FOC_LIFETIMEBOUND {
    for (const char letter : text) {
      put(letter);
    }
    return *this;
  }

  [[nodiscard]] std::string_view view() const noexcept FOC_LIFETIMEBOUND {
    return spilled_ ? std::string_view(spill_) : std::string_view(room_.data(), size_);
  }
  // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor,misc-explicit-constructor): read as text wherever text is read
  operator std::string_view() const noexcept FOC_LIFETIMEBOUND { return view(); }
  [[nodiscard]] bool empty() const noexcept { return view().empty(); }
  [[nodiscard]] std::size_t size() const noexcept { return view().size(); }
  // It outgrew its room and went on to the heap.
  [[nodiscard]] bool spilled() const noexcept { return spilled_; }

  friend bool operator==(const FixedText& text, std::string_view other) noexcept {
    return text.view() == other;
  }

 private:
  // Where std::format writes: a letter at a time, into the room while it lasts.
  struct Writer {
    // NOLINTNEXTLINE(readability-identifier-naming): what an iterator is asked for
    using difference_type = std::ptrdiff_t;
    FixedText* text = nullptr;
    Writer& operator*() noexcept FOC_LIFETIMEBOUND { return *this; }
    Writer& operator++() noexcept FOC_LIFETIMEBOUND { return *this; }
    Writer operator++(int) noexcept { return *this; }
    Writer& operator=(char letter) FOC_LIFETIMEBOUND {
      text->put(letter);
      return *this;
    }
  };

  void put(char letter) {
    if (!spilled_) {
      if (size_ < Room) {
        room_.at(size_) = letter;
        ++size_;
        return;
      }
      spill_.reserve(Room * 2);
      spill_.assign(room_.data(), size_);
      spilled_ = true;
    }
    spill_.push_back(letter);
  }

  std::array<char, Room> room_{};
  std::size_t size_ = 0;
  bool spilled_ = false;
  std::string spill_;
};

// A line of a page: room for what one line of text holds.
inline constexpr std::size_t kLineRoom = 256;
using Line = FixedText<kLineRoom>;

// A Line formatted, as std::format would make a std::string.
template <class... Args>
[[nodiscard]] Line say(std::format_string<Args...> format, const Args&... args) {
  return Line(format, args...);
}

}  // namespace foc

// A FixedText is formatted as its text.
template <std::size_t Room>
struct std::formatter<foc::FixedText<Room>, char> : std::formatter<std::string_view, char> {
  template <class Context>
  auto format(const foc::FixedText<Room>& text, Context& context) const {
    return std::formatter<std::string_view, char>::format(text.view(), context);
  }
};
