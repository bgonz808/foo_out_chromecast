// The names of the zip entries a reader comes to (core/video/host/zip_names.h): from a
// read holding a whole local header and name, from a header read alone and its name in
// the next read (minizip's way), never from bytes that only look like part of one.
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/video/host/zip_names.h"
#include "testing.h"

namespace {

using foc::video::ZipNames;
using Bytes = std::vector<std::byte>;
using Names = std::vector<std::string>;

void add_text(Bytes& bytes, std::string_view text) {
  for (const char letter : text) {
    bytes.push_back(static_cast<std::byte>(letter));
  }
}

// A local header for `name`: the signature, 22 bytes of fields, the name's length, no
// extra field.
Bytes header_for(std::string_view name) {
  constexpr std::size_t kFields = 22;
  constexpr unsigned kByteBits = 8;
  constexpr unsigned kLowByte = 0xFF;
  Bytes bytes;
  add_text(bytes, "PK");
  bytes.push_back(std::byte{3});
  bytes.push_back(std::byte{4});
  bytes.insert(bytes.end(), kFields, std::byte{0});
  const auto length = static_cast<unsigned>(name.size());
  bytes.push_back(static_cast<std::byte>(length & kLowByte));
  bytes.push_back(static_cast<std::byte>((length >> kByteBits) & kLowByte));
  bytes.push_back(std::byte{0});  // no extra field
  bytes.push_back(std::byte{0});
  return bytes;
}

Names names_of(ZipNames& names, const Bytes& read) {
  Names told;
  names.read(std::span<const std::byte>(read), [&told](std::string_view name) { told.emplace_back(name); });
  return told;
}

FOC_TEST(a_zip_entry_name_is_told_from_one_read_or_from_the_read_after_its_header) {
  constexpr std::string_view kPreset = "Presets/Dancer/Aurora/$$$ Royal - Mashup (257).milk";
  ZipNames names;
  // A whole header, its name and data after it, in one read (a reader of big blocks).
  Bytes whole = header_for(kPreset);
  add_text(whole, kPreset);
  add_text(whole, "[preset00]\nfRating=3.0\n");
  FOC_CHECK((names_of(names, whole) == Names{std::string(kPreset)}));
  // The header alone, then its name: told with the second read.
  FOC_CHECK(names_of(names, header_for(kPreset)).empty());
  Bytes name_read;
  add_text(name_read, kPreset);
  FOC_CHECK((names_of(names, name_read) == Names{std::string(kPreset)}));
  // A read after that is data again, not a name.
  FOC_CHECK(names_of(names, name_read).empty());
}

FOC_TEST(bytes_that_are_not_a_whole_zip_header_tell_no_name) {
  ZipNames names;
  Bytes noise;
  add_text(noise, "PK");
  noise.push_back(std::byte{1});
  noise.push_back(std::byte{2});  // a central directory entry's signature, not a local one
  noise.insert(noise.end(), 40, std::byte{0});
  FOC_CHECK(names_of(names, noise).empty());
  // A header whose name runs past the read: left out, and the next read is not taken
  // for it.
  Bytes cut = header_for("Presets/a long name.milk");
  add_text(cut, "Presets/a lo");
  FOC_CHECK(names_of(names, cut).empty());
  Bytes after;
  add_text(after, "ng name.milk");
  FOC_CHECK(names_of(names, after).empty());
  // Fewer than a header's bytes: nothing.
  constexpr std::ptrdiff_t kSome = 10;
  const Bytes short_header = header_for("x");
  FOC_CHECK(names_of(names, Bytes(short_header.begin(), short_header.begin() + kSome)).empty());
}

}  // namespace
