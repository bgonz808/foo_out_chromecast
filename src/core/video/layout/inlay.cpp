#include "core/video/layout/inlay.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/jewel_case.h"
#include "core/video/layout/release_runs.h"

namespace foc::video::layout {
namespace {

// A spine's text: its size across the spine, its room from each end, the share of the length the
// spine's own line may take (the label's the rest, after a gap).
constexpr float kSpineText = 0.5F;
constexpr float kMostSpineText =
    0.035F;  // of the spine's length: a thick case's text no larger than a book's
constexpr float kSpineEnds = 0.04F;
constexpr float kSpineShare = 0.64F;
constexpr float kSpineGap = 0.03F;
// The tracklist: inset on the back, at least this many rows' room (a short list is not large).
constexpr float kListSide = 0.14F;
constexpr float kListTop = 0.12F;
constexpr float kLeastRows = 12.0F;
constexpr float kHalf = 0.5F;

}  // namespace

std::uint64_t release_text_key(const ReleaseText& text) noexcept {
  constexpr std::uint64_t kPrime = 1099511628211ULL;
  std::uint64_t key = release_hash(text.spine);
  key = (key * kPrime) ^ release_hash(text.label);
  for (const std::wstring& part : text.spine_parts) {
    key = (key * kPrime) ^ release_hash(part);
  }
  for (std::uint32_t at = 0; at < std::min<std::size_t>(text.track_count, text.tracks.size()); ++at) {
    key = (key * kPrime) ^ release_hash(text.tracks.at(at));
  }
  key = (key * kPrime) ^ text.track_count;
  key = (key * kPrime) ^ text.discs;  // (a thicker case: drawn again)
  key = (key * kPrime) ^ (text.face_out ? 1U : 0U);
  return key == 0 ? 1 : key;
}

InlayLayout inlay_layout(const CaseShape& shape, float pixels_per_mm, std::uint32_t most_side) noexcept {
  const InlayPanels panels = inlay_panels(shape);
  const float across =
      std::max(hinge_wall(shape), 0.0F) + std::max(shape.width, 1.0F) + std::max(opening_wall(shape), 0.0F);
  const float down = std::max(shape.height, 1.0F);
  const auto most = static_cast<float>(std::max<std::uint32_t>(most_side, 1));
  const float scale = std::min({std::max(pixels_per_mm, 0.0F), most / across, most / down});
  InlayLayout made;
  made.width = std::max<std::uint32_t>(static_cast<std::uint32_t>(std::ceil(across * scale)), 1);
  made.height = std::max<std::uint32_t>(static_cast<std::uint32_t>(std::ceil(down * scale)), 1);
  const auto width = static_cast<float>(made.width);
  const auto height = static_cast<float>(made.height);
  made.left_spine = Box{.left = 0.0F, .top = 0.0F, .right = panels.left_end * width, .bottom = height};
  made.back =
      Box{.left = made.left_spine.right, .top = 0.0F, .right = panels.right_start * width, .bottom = height};
  made.right_spine = Box{.left = made.back.right, .top = 0.0F, .right = width, .bottom = height};

  // The spines' text: the narrower spine says how large it may be (both carry the same).
  const float spine_across = std::min(made.left_spine.width(), made.right_spine.width());
  made.spine_size = std::min(spine_across * kSpineText, height * kMostSpineText);
  const float ends = height * kSpineEnds;
  const float line_top = (spine_across - made.spine_size) * kHalf;
  const float main_end = ends + ((height - ends - ends) * kSpineShare);
  made.spine_text =
      Box{.left = ends, .top = line_top, .right = main_end, .bottom = line_top + made.spine_size};
  made.label_text = Box{.left = main_end + (height * kSpineGap),
                        .top = line_top,
                        .right = height - ends,
                        .bottom = line_top + made.spine_size};

  // The tracklist.
  const Box& back = made.back;
  made.tracklist = Box{.left = back.left + (back.width() * kListSide),
                       .top = back.top + (back.height() * kListTop),
                       .right = back.right - (back.width() * kListSide),
                       .bottom = back.bottom - (back.height() * kListTop)};
  made.row_height = made.tracklist.height() / std::max(kLeastRows, static_cast<float>(kInlayTracks));
  return made;
}

}  // namespace foc::video::layout
