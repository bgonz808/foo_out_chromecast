#include "copy_names.h"

#include <cstddef>
#include <set>
#include <string>
#include <string_view>

namespace foc::video {
namespace {

// Where the digits beginning at `from` end (`from` itself if there is none).
std::size_t digits_end(std::string_view text, std::size_t from) noexcept {
  std::size_t at = from;
  while (at < text.size() && text[at] >= '0' && text[at] <= '9') {
    ++at;
  }
  return at;
}

}  // namespace

std::set<std::string> copy_names_in(std::string_view text) {
  std::set<std::string> found;
  std::size_t from = 0;
  while (true) {
    const std::size_t stem = text.find(kCopyNameStem, from);
    if (stem == std::string_view::npos) {
      break;
    }
    const std::size_t first = stem + kCopyNameStem.size();
    const std::size_t first_end = digits_end(text, first);
    const bool dash = first_end > first && first_end < text.size() && text[first_end] == '-';
    const std::size_t second_end = dash ? digits_end(text, first_end + 1) : first_end;
    if (dash && second_end > first_end + 1) {
      found.emplace(text.substr(stem, second_end - stem));
      from = second_end;
    } else {
      from = first;  // not a name: on, past this stem
    }
  }
  return found;
}

}  // namespace foc::video
