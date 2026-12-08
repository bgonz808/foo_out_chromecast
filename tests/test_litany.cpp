// Layout C's litany (core/video/layout/litany.h): each line from the parts the track has,
// joined by a dot; lines turned off take no room; the audio's badges.
#include <cstdint>
#include <string>
#include <string_view>

#include "core/video/layout/litany.h"
#include "testing.h"

namespace {

using foc::video::layout::assemble;
using foc::video::layout::Field;
using foc::video::layout::Fields;
using foc::video::layout::index_of;
using foc::video::layout::kAllLines;
using foc::video::layout::kSeparator;
using foc::video::layout::Line;
using foc::video::layout::Litany;

Fields the_mockups_track() {
  Fields fields;
  const auto set = [&fields](Field field, std::wstring_view text) { fields.at(index_of(field)) = text; };
  set(Field::Title, L"Three Minutes of Pink Noise");
  set(Field::Artist, L"The Test Signals");
  set(Field::Album, L"Layouts in Pink Noise");
  set(Field::Date, L"2026-03-01");
  set(Field::AlbumArtist, L"The Test Signals");
  set(Field::Track, L"03");
  set(Field::Tracks, L"12");
  set(Field::Disc, L"1");
  set(Field::Discs, L"2");
  set(Field::Genre, L"Electronic");
  set(Field::Label, L"Test Tone Records");
  set(Field::Catalog, L"TTR-0042");
  set(Field::Codec, L"FLAC");
  set(Field::Bits, L"24");
  set(Field::Rate, L"44100");
  set(Field::Bitrate, L"726");
  set(Field::Channels, L"2");
  return fields;
}

std::wstring joined(std::wstring_view one, std::wstring_view two, std::wstring_view three = {}) {
  std::wstring line(one);
  for (const std::wstring_view part : {two, three}) {
    if (!part.empty()) {
      line += kSeparator;
      line += part;
    }
  }
  return line;
}

std::wstring line_of(const Litany& litany, Line line) {
  return litany.lines.at(static_cast<std::size_t>(line));
}

FOC_TEST(litany_the_mockups_lines) {
  Litany litany;
  assemble(the_mockups_track(), kAllLines, litany);
  FOC_CHECK(line_of(litany, Line::Title) == L"Three Minutes of Pink Noise");
  FOC_CHECK(line_of(litany, Line::Artist) == L"The Test Signals");
  FOC_CHECK(line_of(litany, Line::Album) == L"Layouts in Pink Noise (2026)");
  FOC_CHECK(line_of(litany, Line::Numbers) == joined(L"The Test Signals", L"track 3 of 12", L"disc 1 of 2"));
  FOC_CHECK(line_of(litany, Line::Label) == joined(L"Electronic", L"Test Tone Records", L"TTR-0042"));
  FOC_CHECK(litany.badges.at(0) == L"FLAC" && litany.badges.at(1) == L"24/44.1" &&
            litany.badges.at(2) == L"726 kbps" && litany.badges.at(3) == L"2ch");
}

FOC_TEST(litany_parts_the_track_lacks_leave_no_gap) {
  Fields fields = the_mockups_track();
  fields.at(index_of(Field::Genre)).clear();
  fields.at(index_of(Field::Catalog)).clear();
  fields.at(index_of(Field::Tracks)).clear();
  fields.at(index_of(Field::Discs)) = L"1";  // one disc: not worth a word
  fields.at(index_of(Field::Date)).clear();
  fields.at(index_of(Field::Bits)).clear();
  Litany litany;
  assemble(fields, kAllLines, litany);
  FOC_CHECK(line_of(litany, Line::Label) == L"Test Tone Records");
  FOC_CHECK(line_of(litany, Line::Numbers) == joined(L"The Test Signals", L"track 3"));
  FOC_CHECK(line_of(litany, Line::Album) == L"Layouts in Pink Noise");
  FOC_CHECK(litany.badges.at(1) == L"44.1 kHz");
  Fields bare;
  bare.at(index_of(Field::Title)) = L"track01.flac";
  assemble(bare, kAllLines, litany);
  FOC_CHECK(line_of(litany, Line::Title) == L"track01.flac");
  for (std::size_t line = 1; line < litany.lines.size(); ++line) {
    FOC_CHECK(litany.lines.at(line).empty());
  }
  for (const std::wstring& badge : litany.badges) {
    FOC_CHECK(badge.empty());
  }
}

FOC_TEST(litany_lines_turned_off_are_empty) {
  constexpr std::uint32_t kTitleAndBadges =
      (1U << static_cast<unsigned>(Line::Title)) | (1U << static_cast<unsigned>(Line::Badges));
  Litany litany;
  assemble(the_mockups_track(), kTitleAndBadges, litany);
  FOC_CHECK(!line_of(litany, Line::Title).empty() && line_of(litany, Line::Artist).empty() &&
            line_of(litany, Line::Label).empty());
  FOC_CHECK(litany.badges.at(0) == L"FLAC");
  assemble(the_mockups_track(), 0, litany);
  FOC_CHECK(line_of(litany, Line::Title).empty() && litany.badges.at(0).empty());
}

FOC_TEST(litany_rates_and_years) {
  std::wstring rate;
  foc::video::layout::rate_text(L"44100", rate);
  FOC_CHECK(rate == L"44.1");
  foc::video::layout::rate_text(L"48000", rate);
  FOC_CHECK(rate == L"48");
  foc::video::layout::rate_text(L"22050", rate);
  FOC_CHECK(rate == L"22.05");
  foc::video::layout::rate_text(L"192000", rate);
  FOC_CHECK(rate == L"192");
  foc::video::layout::rate_text(L"?", rate);
  FOC_CHECK(rate.empty());
  FOC_CHECK(foc::video::layout::year_of(L"1999-12-31") == L"1999");
  FOC_CHECK(foc::video::layout::year_of(L"circa 1950") == L"circa 1950");
}

}  // namespace
