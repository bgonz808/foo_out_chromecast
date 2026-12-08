// A jewel case as thick as its release's discs (layout C's 3D style; the user, 2026-12-08): the
// Thickness setting (a real case's 10.4 mm by default), and 8 mm more for each pair of discs past
// the first two - 1-2 discs +0, 3-4 +8, 5-6 +16, 7 and more +24 (the most). A release's discs: the
// most any of its tracks tells - %totaldiscs%, or the track's own %discnumber% (some files carry
// only that: a track on disc 3 means at least three). Not known, or not a number: no more than
// the setting. Pure, unit tested.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace foc::video::layout {

inline constexpr std::uint32_t kDiscStepTenths = 80;  // a step: 8 mm (tenths, as the setting's)
inline constexpr std::uint32_t kMostDiscSteps = 3;    // 24 mm more at most
inline constexpr std::uint32_t kCaseThicknesses = kMostDiscSteps + 1;  // the most a band may hold

namespace disc_tags {

inline constexpr std::uint32_t kMostTold = 999;  // a larger number is taken as this one

// A tag's whole number ("2", "02", " 3 "); 0 for anything else ("", "two", "2a", "1, 2").
[[nodiscard]] constexpr std::uint32_t whole_number(std::wstring_view text) noexcept {
  constexpr std::uint32_t kBase = 10;
  const auto first = text.find_first_not_of(L' ');
  if (first == std::wstring_view::npos) {
    return 0;
  }
  const std::wstring_view digits = text.substr(first, text.find_last_not_of(L' ') + 1 - first);
  std::uint32_t value = 0;
  for (const wchar_t character : digits) {
    if (character < L'0' || character > L'9') {
      return 0;
    }
    value = std::min((value * kBase) + static_cast<std::uint32_t>(character - L'0'), kMostTold);
  }
  return value;
}

}  // namespace disc_tags

// What one track's tags tell of its release's discs: `number` is its %discnumber% ("2", "02";
// "2/6": disc 2 of 6), `total` its %totaldiscs%. 0: nothing.
[[nodiscard]] constexpr std::uint32_t discs_told(std::wstring_view number, std::wstring_view total) noexcept {
  const auto slash = number.find(L'/');
  const std::uint32_t own = disc_tags::whole_number(number.substr(0, slash));
  const std::uint32_t of =
      slash == std::wstring_view::npos ? 0 : disc_tags::whole_number(number.substr(slash + 1));
  return std::max({own, of, disc_tags::whole_number(total)});
}

// The 8 mm steps for a release of `discs` (0: not known): one per pair past the first two.
[[nodiscard]] constexpr std::uint32_t disc_steps(std::uint32_t discs) noexcept {
  const std::uint32_t pairs = (discs / 2) + (discs % 2);
  return pairs == 0 ? 0 : std::min(pairs - 1, kMostDiscSteps);
}

// A case's thickness, tenths of a millimetre: the setting's and `steps` (disc_steps) more.
[[nodiscard]] constexpr std::uint32_t case_thickness(std::uint32_t setting, std::uint32_t steps) noexcept {
  return setting + (std::min(steps, kMostDiscSteps) * kDiscStepTenths);
}

}  // namespace foc::video::layout
