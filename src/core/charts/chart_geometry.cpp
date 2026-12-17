#include "chart_geometry.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace foc::charts {
namespace {

// Labels side by side, placed as one: as near as it can be to where its members want
// to be (the mean of what each wants, less its place within the block).
struct Block {
  double wanted = 0.0;  // the sum, over its members, of the block start each would like
  int members = 0;
  int width = 0;
  int start = 0;
};

int settle(const Block& block, int left, int right) {
  const auto mean = static_cast<int>(std::lround(block.wanted / block.members));
  return std::clamp(mean, left, std::max(right - block.width, left));
}

// The starts of `shown` (indices into `labels`, in the ticks' order), if they fit.
std::optional<std::pmr::vector<int>> spread(std::span<const Label> labels, std::span<const std::size_t> shown,
                                            int left, int right, int gap, std::pmr::memory_resource* memory) {
  std::pmr::vector<Block> blocks(memory);
  blocks.reserve(shown.size());
  for (const std::size_t index : shown) {
    const Label& label = labels[index];
    constexpr double kHalf = 0.5;
    Block block{.wanted = static_cast<double>(label.tick) - (static_cast<double>(label.width) * kHalf),
                .members = 1,
                .width = label.width,
                .start = 0};
    block.start = settle(block, left, right);
    // Into the block before it for as long as the two would touch: then they are
    // placed as one, about the middle of what all their members want.
    while (!blocks.empty() && blocks.back().start + blocks.back().width + gap > block.start) {
      const Block& before = blocks.back();
      const int shift = before.width + gap;
      block = Block{.wanted = before.wanted + block.wanted - (static_cast<double>(block.members) * shift),
                    .members = before.members + block.members,
                    .width = shift + block.width,
                    .start = 0};
      block.start = settle(block, left, right);
      blocks.pop_back();
    }
    if (block.width > right - left) {
      return std::nullopt;
    }
    blocks.push_back(block);
  }
  std::pmr::vector<int> starts(memory);
  starts.reserve(shown.size());
  std::size_t next = 0;
  for (const Block& block : blocks) {
    int at = block.start;
    for (int member = 0; member < block.members; ++member) {
      starts.push_back(at);
      at += labels[shown[next]].width + gap;
      ++next;
    }
  }
  return starts;
}

// Which of `shown` to leave out: not an end; the one whose tick is nearest a
// neighbour's, and of several as near, the one nearest the middle. With only the ends
// left, the last.
std::size_t one_to_drop(std::span<const Label> labels, std::span<const std::size_t> shown) {
  constexpr std::size_t kEndsOnly = 2;
  if (shown.size() <= kEndsOnly) {
    return shown.size() - 1;
  }
  std::size_t drop = 1;
  int nearest = std::numeric_limits<int>::max();
  std::size_t from_middle = shown.size();
  for (std::size_t place = 1; place + 1 < shown.size(); ++place) {
    const int tick = labels[shown[place]].tick;
    const int near = std::min(tick - labels[shown[place - 1]].tick, labels[shown[place + 1]].tick - tick);
    const std::size_t twice = place * 2;
    const std::size_t off =
        twice > shown.size() - 1 ? twice - (shown.size() - 1) : (shown.size() - 1) - twice;
    if (near < nearest || (near == nearest && off < from_middle)) {
      nearest = near;
      from_middle = off;
      drop = place;
    }
  }
  return drop;
}

}  // namespace

int axis_position(std::uint32_t value, int slot, std::span<const std::uint32_t> edges) noexcept {
  if (edges.empty() || slot <= 0) {
    return 0;
  }
  const auto above = std::ranges::upper_bound(edges, value);
  // (A value below the first edge - there is none, the first is 0 - would be bucket 0.)
  const std::size_t bucket = above == edges.begin() ? 0 : static_cast<std::size_t>(above - edges.begin()) - 1;
  const std::uint64_t low = edges[bucket];
  // The last bucket has no upper edge: one more doubling (or one unit, from 0).
  const std::uint64_t high =
      bucket + 1 < edges.size() ? edges[bucket + 1] : std::max<std::uint64_t>(low * 2, low + 1);
  const std::uint64_t span = std::max<std::uint64_t>(high - low, 1);
  const std::uint64_t within = std::clamp<std::uint64_t>(value, low, high) - low;
  return (static_cast<int>(bucket) * slot) +
         static_cast<int>((within * static_cast<std::uint64_t>(slot)) / span);
}

CountText compact_count(std::uint64_t count) {
  constexpr std::uint64_t kThousand = 1000;
  constexpr std::uint64_t kMillion = kThousand * kThousand;
  constexpr std::uint64_t kAsItIs = 10 * kThousand;
  constexpr std::uint64_t kTenth = 10;
  if (count < kAsItIs) {
    return CountText("{}", count);
  }
  if (count < kMillion) {
    return CountText("{}k", count / kThousand);
  }
  if (count < kTenth * kMillion) {
    return CountText("{}.{}M", count / kMillion, (count % kMillion) / (kMillion / kTenth));
  }
  return CountText("{}M", count / kMillion);
}

std::pmr::vector<std::optional<int>> place_labels(std::span<const Label> labels, int left, int right, int gap,
                                                  std::pmr::memory_resource* memory) {
  std::pmr::vector<std::optional<int>> placed(labels.size(), memory);
  // In the ticks' order (labels on one tick: in the order given - the index decides, so no
  // stable sort and its scratch from the heap is needed).
  std::pmr::vector<std::size_t> shown(labels.size(), memory);
  std::iota(shown.begin(), shown.end(), std::size_t{0});
  std::ranges::sort(shown, [labels](std::size_t one, std::size_t other) {
    return labels[one].tick != labels[other].tick ? labels[one].tick < labels[other].tick : one < other;
  });
  while (!shown.empty()) {
    if (const std::optional<std::pmr::vector<int>> starts =
            spread(labels, shown, left, right, std::max(gap, 0), memory);
        starts) {
      for (std::size_t place = 0; place < shown.size(); ++place) {
        placed[shown[place]] = (*starts)[place];
      }
      break;
    }
    shown.erase(shown.begin() + static_cast<std::ptrdiff_t>(one_to_drop(labels, shown)));
  }
  return placed;
}

std::pmr::vector<int> split_bar(int height, std::span<const std::uint64_t> counts,
                                std::pmr::memory_resource* memory) {
  std::pmr::vector<int> parts(counts.size(), 0, memory);
  long double all = 0.0L;
  for (const std::uint64_t count : counts) {
    all += static_cast<long double>(count);
  }
  if (height <= 0 || all <= 0.0L) {
    return parts;
  }
  int given = 0;
  for (std::size_t index = 0; index < counts.size(); ++index) {
    if (counts[index] != 0) {
      const auto share = static_cast<int>((static_cast<long double>(counts[index]) / all) * height);
      parts[index] = std::max(share, 1);
      given += parts[index];
    }
  }
  // What rounding left over goes to the largest part; what the "at least a pixel"
  // took too much comes off the largest - and where there are more series than
  // pixels, the smallest ones go without.
  const auto largest = [&parts] { return std::ranges::max_element(parts); };
  if (given < height) {
    *largest() += height - given;
    return parts;
  }
  while (given > height) {
    const auto most = largest();
    if (*most > 1) {
      --*most;
      --given;
      continue;
    }
    std::size_t least = counts.size();
    for (std::size_t index = 0; index < counts.size(); ++index) {
      if (parts[index] != 0 && (least == counts.size() || counts[index] < counts[least])) {
        least = index;
      }
    }
    parts[least] = 0;
    --given;
  }
  return parts;
}

std::pmr::vector<bool> keep_clear(std::span<const Box> boxes, std::pmr::memory_resource* memory) {
  std::pmr::vector<bool> kept(boxes.size(), false, memory);
  for (std::size_t index = 0; index < boxes.size(); ++index) {
    const Box& box = boxes[index];
    bool clear = box.right > box.left && box.bottom > box.top;
    for (std::size_t before = 0; clear && before < index; ++before) {
      const Box& other = boxes[before];
      clear = !kept[before] || box.right <= other.left || other.right <= box.left ||
              box.bottom <= other.top || other.bottom <= box.top;
    }
    kept[index] = clear;
  }
  return kept;
}

}  // namespace foc::charts
