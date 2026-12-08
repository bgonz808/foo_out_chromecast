#include "core/video/layout/litany.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace foc::video::layout {
namespace {

constexpr std::size_t kYearDigits = 4;
constexpr std::uint64_t kPerKilo = 1000;
constexpr std::uint64_t kDecimalBase = 10;

[[nodiscard]] constexpr bool digit(wchar_t character) noexcept {
  return character >= L'0' && character <= L'9';
}

// A whole number written in decimal digits only; none otherwise (or past 18 digits).
[[nodiscard]] std::optional<std::uint64_t> number_of(std::wstring_view text) noexcept {
  constexpr std::size_t kMostDigits = 18;
  if (text.empty() || text.size() > kMostDigits) {
    return std::nullopt;
  }
  std::uint64_t value = 0;
  for (const wchar_t character : text) {
    if (!digit(character)) {
      return std::nullopt;
    }
    value = (value * kDecimalBase) + static_cast<std::uint64_t>(character - L'0');
  }
  return value;
}

// A track or disc number without the zeros it was padded with ("03" -> "3").
[[nodiscard]] std::wstring_view unpadded(std::wstring_view number FOC_LIFETIMEBOUND) noexcept {
  if (!number_of(number)) {
    return number;
  }
  const std::size_t first = number.find_first_not_of(L'0');
  return first == std::wstring_view::npos ? number.substr(number.size() - 1) : number.substr(first);
}

// `part` after the line's earlier parts, a separator between.
void add(std::wstring& line, std::wstring_view part) {
  if (part.empty()) {
    return;
  }
  if (!line.empty()) {
    line += kSeparator;
  }
  line += part;
}

// "track 3 of 12", "disc 1": `what`, the number, and the count when known; empty without a number.
void numbered(std::wstring_view what, std::wstring_view number, std::wstring_view count, std::wstring& out) {
  out.clear();
  if (number.empty()) {
    return;
  }
  out += what;
  out += L' ';
  out += unpadded(number);
  if (!count.empty()) {
    out += L" of ";
    out += unpadded(count);
  }
}

}  // namespace

std::wstring_view year_of(std::wstring_view date FOC_LIFETIMEBOUND) noexcept {
  if (date.size() >= kYearDigits && digit(date[0]) && digit(date[1]) && digit(date[2]) && digit(date[3])) {
    return date.substr(0, kYearDigits);
  }
  return date;
}

void rate_text(std::wstring_view rate, std::wstring& out) {
  out.clear();
  const std::optional<std::uint64_t> value = number_of(rate);
  if (!value || *value == 0) {
    return;
  }
  out += std::to_wstring(*value / kPerKilo);
  std::uint64_t fraction = *value % kPerKilo;
  if (fraction == 0) {
    return;
  }
  // Three decimals, those that are 0 at the end dropped.
  constexpr std::size_t kDecimals = 3;
  std::array<wchar_t, kDecimals> decimals{};
  for (std::size_t place = kDecimals; place > 0; --place) {
    decimals.at(place - 1) = static_cast<wchar_t>(L'0' + static_cast<wchar_t>(fraction % kDecimalBase));
    fraction /= kDecimalBase;
  }
  std::size_t kept = kDecimals;
  while (kept > 0 && decimals.at(kept - 1) == L'0') {
    --kept;
  }
  out += L'.';
  out.append(decimals.data(), kept);
}

void assemble(const Fields& fields, std::uint32_t lines, Litany& out) {
  const auto field = [&fields](Field which) -> std::wstring_view { return fields.at(index_of(which)); };
  for (std::wstring& line : out.lines) {
    line.clear();
  }
  for (std::wstring& badge : out.badges) {
    badge.clear();
  }
  std::wstring part;
  if (shows(lines, Line::Title)) {
    out.lines.at(static_cast<std::size_t>(Line::Title)) = field(Field::Title);
  }
  if (shows(lines, Line::Artist)) {
    out.lines.at(static_cast<std::size_t>(Line::Artist)) = field(Field::Artist);
  }
  if (shows(lines, Line::Album)) {
    std::wstring& line = out.lines.at(static_cast<std::size_t>(Line::Album));
    const std::wstring_view album = field(Field::Album);
    const std::wstring_view year = year_of(field(Field::Date));
    line = album.empty() ? year : album;
    if (!album.empty() && !year.empty()) {
      line += L" (";
      line += year;
      line += L')';
    }
  }
  if (shows(lines, Line::Numbers)) {
    std::wstring& line = out.lines.at(static_cast<std::size_t>(Line::Numbers));
    add(line, field(Field::AlbumArtist));
    numbered(L"track", field(Field::Track), field(Field::Tracks), part);
    add(line, part);
    // A disc's number only where there are several (or the count is not known).
    if (unpadded(field(Field::Discs)) != L"1") {
      numbered(L"disc", field(Field::Disc), field(Field::Discs), part);
      add(line, part);
    }
  }
  if (shows(lines, Line::Label)) {
    std::wstring& line = out.lines.at(static_cast<std::size_t>(Line::Label));
    add(line, field(Field::Genre));
    add(line, field(Field::Label));
    add(line, field(Field::Catalog));
  }
  if (shows(lines, Line::Badges)) {
    constexpr std::size_t kCodec = 0;
    constexpr std::size_t kFormat = 1;
    constexpr std::size_t kBitrate = 2;
    constexpr std::size_t kChannels = 3;
    out.badges.at(kCodec) = field(Field::Codec);
    rate_text(field(Field::Rate), part);
    std::wstring& format = out.badges.at(kFormat);
    const std::wstring_view bits = field(Field::Bits);
    if (!bits.empty() && !part.empty()) {
      format = bits;
      format += L'/';
      format += part;
    } else if (!part.empty()) {
      format = part;
      format += L" kHz";
    } else if (!bits.empty()) {
      format = bits;
      format += L" bit";
    }
    if (!field(Field::Bitrate).empty()) {
      out.badges.at(kBitrate) = field(Field::Bitrate);
      out.badges.at(kBitrate) += L" kbps";
    }
    if (number_of(field(Field::Channels))) {
      out.badges.at(kChannels) = field(Field::Channels);
      out.badges.at(kChannels) += L"ch";
    }
  }
}

}  // namespace foc::video::layout
