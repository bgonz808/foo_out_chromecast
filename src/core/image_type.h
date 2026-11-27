// Identifies an image format from its leading bytes. Cover art arrives from
// foobar2000 as an opaque blob; the HTTP response needs a Content-Type, and formats
// a Cast device cannot display should not be offered at all.
#pragma once

#include <cstddef>
#include <span>
#include <string_view>

namespace foc {

struct ImageType {
  // MIME type, e.g. "image/jpeg". Empty if the data is not a supported image.
  std::string_view content_type;
  // File extension including the dot, e.g. ".jpg".
  std::string_view extension;
};

// Recognises JPEG, PNG, GIF, WebP and BMP.
[[nodiscard]] ImageType sniff_image_type(std::span<const std::byte> data) noexcept;

}  // namespace foc
