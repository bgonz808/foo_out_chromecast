// Layout C's litany: the lines of text about the track - title; artist; album (year); album
// artist - track - disc; genre - label - catalog; and the audio's badges (codec, bits/rate,
// bitrate, channels). Each line shows only the parts the track has, joined by a dot; a line with
// none takes no room. Which lines show is a setting. Assembled once per track (the strings keep
// their memory from one to the next). Pure, unit tested.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "core/attributes.h"

namespace foc::video::layout {

// The track's fields, as text (title formatting fills them; empty: the track has none).
enum class Field : std::uint8_t {
  Title,
  Artist,
  Album,
  Date,
  AlbumArtist,
  Track,
  Tracks,
  Disc,
  Discs,
  Genre,
  Label,
  Catalog,
  Codec,
  Bits,
  Rate,     // samples a second
  Bitrate,  // kbit/s
  Channels
};
inline constexpr std::size_t kFields = 17;
using Fields = std::array<std::wstring, kFields>;

[[nodiscard]] constexpr std::size_t index_of(Field field) noexcept {
  return static_cast<std::size_t>(field);
}

// The litany's lines, in order.
enum class Line : std::uint8_t { Title, Artist, Album, Numbers, Label, Badges };
inline constexpr std::size_t kLines = 6;
inline constexpr std::size_t kTextLines = 5;  // all but the badges
inline constexpr std::size_t kBadges = 4;
inline constexpr std::uint32_t kAllLines = (1U << kLines) - 1U;

[[nodiscard]] constexpr bool shows(std::uint32_t lines, Line line) noexcept {
  return ((lines >> static_cast<unsigned>(line)) & 1U) != 0;
}

struct Litany {
  std::array<std::wstring, kTextLines> lines;  // by Line; empty: not shown
  std::array<std::wstring, kBadges> badges;    // codec, bits/rate, bitrate, channels; empty: none
  friend bool operator==(const Litany&, const Litany&) = default;
};

// The parts' separator: a middle dot, two spaces either side.
inline constexpr wchar_t kMiddleDot = 0x00B7;
inline constexpr std::array<wchar_t, 5> kSeparatorText{L' ', L' ', kMiddleDot, L' ', L' '};
inline constexpr std::wstring_view kSeparator(kSeparatorText.data(), kSeparatorText.size());

// The lines `lines` (a mask of Line) shows, from `fields`, into `out`.
void assemble(const Fields& fields, std::uint32_t lines, Litany& out);

// "2026" from "2026-03-01" (a date's leading year); the date as it is otherwise.
[[nodiscard]] std::wstring_view year_of(std::wstring_view date FOC_LIFETIMEBOUND) noexcept;
// Samples a second as kHz, its decimals as needed: "44.1", "48", "22.05". Empty if not a number.
void rate_text(std::wstring_view rate, std::wstring& out);

}  // namespace foc::video::layout
