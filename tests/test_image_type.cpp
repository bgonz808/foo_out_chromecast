#include <cstddef>
#include <string_view>
#include <vector>

#include "core/image_type.h"
#include "testing.h"

namespace {

std::vector<std::byte> bytes_of(std::string_view text) {
  std::vector<std::byte> out;
  for (const char ch : text) {
    out.push_back(static_cast<std::byte>(ch));
  }
  return out;
}

std::string_view type_of(std::string_view data) {
  return foc::sniff_image_type(bytes_of(data)).content_type;
}

FOC_TEST(image_type_recognises_supported_formats) {
  FOC_CHECK(type_of("\xFF\xD8\xFF\xE0....JFIF") == "image/jpeg");
  FOC_CHECK(type_of("\x89PNG\r\n\x1A\n....IHDR") == "image/png");
  FOC_CHECK(type_of("GIF89a....") == "image/gif");
  FOC_CHECK(type_of("RIFF....WEBPVP8 ") == "image/webp");
  FOC_CHECK(type_of("BM......") == "image/bmp");
  FOC_CHECK(foc::sniff_image_type(bytes_of("\xFF\xD8\xFF")).extension == ".jpg");
}

FOC_TEST(image_type_rejects_everything_else) {
  FOC_CHECK(type_of("").empty());
  FOC_CHECK(type_of("\xFF\xD8").empty());          // truncated JPEG marker
  FOC_CHECK(type_of("RIFF....WAVEfmt ").empty());  // RIFF, but audio
  FOC_CHECK(type_of("RIFF....WEB").empty());       // truncated before the tag ends
  FOC_CHECK(type_of("<html>").empty());
  FOC_CHECK(foc::sniff_image_type({}).extension.empty());
}

}  // namespace
