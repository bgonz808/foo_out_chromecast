// Layout C's Shelf: which releases' cases face out (their covers toward the viewer, the neighbors
// parting for them - case_spacing.h). As often as the setting says, the same releases each time
// (chosen by the release's key, not by chance per picture: a skip never turns a case about); a
// title formatting condition, when set, narrows them to the releases it is true of. Pure, unit
// tested.
#pragma once

#include <cstdint>
#include <string_view>

namespace foc::video::layout {

enum class FaceOut : std::uint8_t {
  Never,
  NowAndThen,  // one release in 8
  Often,       // one in 3
  Always       // every one (the condition's, when set)
};

namespace face_out {

inline constexpr std::uint64_t kNowAndThen = 8;
inline constexpr std::uint64_t kOften = 3;

// A release's key spread over all 64 bits (SplitMix64's finish): neighbors' keys pick unalike.
[[nodiscard]] constexpr std::uint64_t spread(std::uint64_t key) noexcept {
  constexpr std::uint64_t kFirst = 0xBF58476D1CE4E5B9ULL;
  constexpr std::uint64_t kSecond = 0x94D049BB133111EBULL;
  constexpr unsigned kShift1 = 30;
  constexpr unsigned kShift2 = 27;
  constexpr unsigned kShift3 = 31;
  key = (key ^ (key >> kShift1)) * kFirst;
  key = (key ^ (key >> kShift2)) * kSecond;
  return key ^ (key >> kShift3);
}

}  // namespace face_out

// What a condition's text says: anything but nothing (or blanks) and "0" is true - $if's way, and
// "0" for the functions that print it when false.
[[nodiscard]] constexpr bool condition_true(std::wstring_view text) noexcept {
  const auto first = text.find_first_not_of(L' ');
  if (first == std::wstring_view::npos) {
    return false;
  }
  const std::wstring_view kept = text.substr(first, text.find_last_not_of(L' ') + 1 - first);
  return kept != L"0";
}

// Whether the release `key` faces out: as often as `how` says, if `told` (its condition's word; true
// where none is set).
[[nodiscard]] constexpr bool faces_out(FaceOut how, std::uint64_t key, bool told) noexcept {
  if (!told) {
    return false;
  }
  switch (how) {
    case FaceOut::Never:
      return false;
    case FaceOut::NowAndThen:
      return face_out::spread(key) % face_out::kNowAndThen == 0;
    case FaceOut::Often:
      return face_out::spread(key) % face_out::kOften == 0;
    case FaceOut::Always:
      return true;
  }
  return false;
}

}  // namespace foc::video::layout
