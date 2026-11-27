#include "image_type.h"

#include <algorithm>
#include <array>

namespace foc {
namespace {

// True if `data` has `signature` at `offset`.
bool has_signature(std::span<const std::byte> data, std::size_t offset, std::string_view signature) noexcept {
  if (data.size() < offset || data.size() - offset < signature.size()) {
    return false;
  }
  return std::ranges::equal(
      data.subspan(offset, signature.size()), signature,
      [](std::byte byte, char expected) { return std::to_integer<char>(byte) == expected; });
}

struct Signature {
  std::size_t offset;
  std::string_view bytes;
  // For container formats: a second marker that must also be present.
  std::size_t second_offset;
  std::string_view second_bytes;
  ImageType type;
};

constexpr std::size_t kWebpTagOffset = 8;

constexpr std::array<Signature, 5> kSignatures{{
    {.offset = 0,
     .bytes = "\xFF\xD8\xFF",
     .second_offset = 0,
     .second_bytes = {},
     .type = {.content_type = "image/jpeg", .extension = ".jpg"}},
    {.offset = 0,
     .bytes = "\x89PNG\r\n\x1A\n",
     .second_offset = 0,
     .second_bytes = {},
     .type = {.content_type = "image/png", .extension = ".png"}},
    {.offset = 0,
     .bytes = "GIF8",
     .second_offset = 0,
     .second_bytes = {},
     .type = {.content_type = "image/gif", .extension = ".gif"}},
    {.offset = 0,
     .bytes = "RIFF",
     .second_offset = kWebpTagOffset,
     .second_bytes = "WEBP",
     .type = {.content_type = "image/webp", .extension = ".webp"}},
    {.offset = 0,
     .bytes = "BM",
     .second_offset = 0,
     .second_bytes = {},
     .type = {.content_type = "image/bmp", .extension = ".bmp"}},
}};

}  // namespace

ImageType sniff_image_type(std::span<const std::byte> data) noexcept {
  const auto match = std::ranges::find_if(kSignatures, [data](const Signature& signature) {
    return has_signature(data, signature.offset, signature.bytes) &&
           has_signature(data, signature.second_offset, signature.second_bytes);
  });
  return match != kSignatures.end() ? match->type : ImageType{};
}

}  // namespace foc
