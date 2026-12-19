#include "core/video/layout/case_room.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <span>

#include "core/video/layout/case_motion.h"
#include "core/video/layout/case_view.h"
#include "core/video/layout/jewel_case.h"

namespace foc::video::layout {
namespace {

constexpr float kHalf = 0.5F;
constexpr float kParallel = 1e-6F;  // a cross product this short: its two axes (nearly) parallel
constexpr int kHalvings = 8;        // a pair's share to 1/256

Vec3 minus(Vec3 one, Vec3 other) noexcept {
  return Vec3{.x = one.x - other.x, .y = one.y - other.y, .z = one.z - other.z};
}

float dot(Vec3 one, Vec3 other) noexcept {
  return (one.x * other.x) + (one.y * other.y) + (one.z * other.z);
}

Vec3 cross(Vec3 one, Vec3 other) noexcept {
  return Vec3{.x = (one.y * other.z) - (one.z * other.y),
              .y = (one.z * other.x) - (one.x * other.z),
              .z = (one.x * other.y) - (one.y * other.x)};
}

// A case as a box in the shared plane's pixels: its middle, its edges' directions, half its size along
// each.
struct Slab {
  Vec3 middle;
  std::array<Vec3, 3> axes{};
  std::array<float, 3> half{};
};

Slab slab_of(const RoomCase& place, const CasePose& pose, float across, float down) noexcept {
  return Slab{
      .middle = Vec3{.x = place.centre_x + across, .y = place.centre_y + down, .z = 0.0F},
      .axes = {posed(pose, Vec3{.x = 1.0F}), posed(pose, Vec3{.y = 1.0F}), posed(pose, Vec3{.z = 1.0F})},
      .half = {place.size.x * place.scale * kHalf, place.size.y * place.scale * kHalf,
               place.size.z * place.scale * kHalf}};
}

// How far a box reaches along `axis` (not unit) from its middle.
float extent(const Slab& slab, Vec3 axis) noexcept {
  return (slab.half[0] * std::fabs(dot(slab.axes[0], axis))) +
         (slab.half[1] * std::fabs(dot(slab.axes[1], axis))) +
         (slab.half[2] * std::fabs(dot(slab.axes[2], axis)));
}

// The separating axis test: the two boxes' own edges' directions and each pair's cross product.
bool apart(const Slab& one, const Slab& other, float clearance) noexcept {
  const Vec3 between = minus(other.middle, one.middle);
  const auto separates = [&](Vec3 axis) {
    const float length = std::sqrt(dot(axis, axis));
    if (length < kParallel) {
      return false;
    }
    return std::fabs(dot(between, axis)) > extent(one, axis) + extent(other, axis) + (clearance * length);
  };
  for (const Vec3& axis : one.axes) {
    if (separates(axis)) {
      return true;
    }
  }
  for (const Vec3& axis : other.axes) {
    if (separates(axis)) {
      return true;
    }
  }
  for (const Vec3& mine : one.axes) {
    for (const Vec3& theirs : other.axes) {
      if (separates(cross(mine, theirs))) {
        return true;
      }
    }
  }
  return false;
}

// Rest, and every corner of a case's range of pose at `share` of its reach (its scatter's roll whole).
constexpr std::size_t kPoses = 9;
std::array<CasePose, kPoses> poses_of(const RoomCase& place, float share) noexcept {
  std::array<CasePose, kPoses> made{};
  made[0] = place.rest;
  const auto way = [](std::size_t corner, unsigned bit) {
    return ((corner >> bit) & 1U) != 0 ? 1.0F : -1.0F;
  };
  for (std::size_t corner = 0; corner + 1 < kPoses; ++corner) {
    made.at(corner + 1) = CasePose{
        .turn = place.rest.turn + (way(corner, 0) * share * place.reach.turn),
        .tip = place.rest.tip + (way(corner, 1) * share * place.reach.tip),
        .roll = place.rest.roll + (way(corner, 2) * (place.loose_roll + (share * place.reach.roll)))};
  }
  return made;
}

// Whether the two, each at most `share` of its reach from rest (and anywhere in its scatter), may meet.
bool may_meet_at(const RoomCase& one, const RoomCase& other, float share) noexcept {
  const std::array<CasePose, kPoses> mine = poses_of(one, share);
  const std::array<CasePose, kPoses> theirs = poses_of(other, share);
  // Scatter: the other's middle moved against this one's, every corner and the middle of their range.
  const float loose_x = one.loose_x + other.loose_x;
  const float loose_y = one.loose_y + other.loose_y;
  const int steps = loose_x > 0.0F || loose_y > 0.0F ? 1 : 0;
  for (int across = -steps; across <= steps; ++across) {
    for (int down = -steps; down <= steps; ++down) {
      for (const CasePose& my_pose : mine) {
        const Slab my_slab = slab_of(one, my_pose, 0.0F, 0.0F);
        for (const CasePose& their_pose : theirs) {
          const Slab their_slab = slab_of(other, their_pose, static_cast<float>(across) * loose_x,
                                          static_cast<float>(down) * loose_y);
          if (!apart(my_slab, their_slab, kRoomClearance)) {
            return true;
          }
        }
      }
    }
  }
  return false;
}

// Whether two cases are too far apart to meet in any pose: each within the sphere of its half diagonal.
bool beyond_reach(const RoomCase& one, const RoomCase& other) noexcept {
  const auto radius = [](const RoomCase& place) {
    return std::sqrt(dot(place.size, place.size)) * kHalf * place.scale;
  };
  const float loose = std::hypot(one.loose_x + other.loose_x, one.loose_y + other.loose_y);
  const float distance = std::hypot(other.centre_x - one.centre_x, other.centre_y - one.centre_y);
  return distance > radius(one) + radius(other) + loose + kRoomClearance;
}

// The largest share of their reach the two may both take and never meet.
float pair_room(const RoomCase& one, const RoomCase& other) noexcept {
  if (!may_meet_at(one, other, 1.0F)) {
    return 1.0F;
  }
  if (may_meet_at(one, other, 0.0F)) {
    return 0.0F;
  }
  float apart_at = 0.0F;
  float meet_at = 1.0F;
  for (int halving = 0; halving < kHalvings; ++halving) {
    const float middle = (apart_at + meet_at) * kHalf;
    (may_meet_at(one, other, middle) ? meet_at : apart_at) = middle;
  }
  return apart_at;
}

// Pairs already found, by what decides their room: the second case's place against the first's, and
// both cases' measures, poses and reaches. A grid's pairs repeat - each a neighbor's moved along.
class Found {
 public:
  // The pair's room, if found already; less than none if not.
  static constexpr float kNotFound = -1.0F;
  [[nodiscard]] float find(const RoomCase& one, const RoomCase& other) const noexcept {
    for (std::size_t at = 0; at < count_; ++at) {
      if (same_pair(pairs_.at(at), one, other)) {
        return pairs_.at(at).room;
      }
    }
    return kNotFound;
  }
  void keep(const RoomCase& one, const RoomCase& other, float room) noexcept {
    pairs_.at(next_) = Pair{.one = one, .other = other, .room = room};
    next_ = (next_ + 1) % pairs_.size();
    count_ = std::min(count_ + 1, pairs_.size());
  }

 private:
  struct Pair {
    RoomCase one;
    RoomCase other;
    float room = 0.0F;
  };
  static bool near(float one, float other) noexcept {
    constexpr float kSame = 1e-3F;
    return std::fabs(one - other) <= kSame * std::max({1.0F, std::fabs(one), std::fabs(other)});
  }
  static bool same_case(const RoomCase& kept, const RoomCase& asked) noexcept {
    return near(kept.scale, asked.scale) && near(kept.size.x, asked.size.x) &&
           near(kept.size.y, asked.size.y) && near(kept.size.z, asked.size.z) &&
           near(kept.rest.turn, asked.rest.turn) && near(kept.rest.tip, asked.rest.tip) &&
           near(kept.rest.roll, asked.rest.roll) && near(kept.reach.turn, asked.reach.turn) &&
           near(kept.reach.tip, asked.reach.tip) && near(kept.reach.roll, asked.reach.roll) &&
           near(kept.loose_x, asked.loose_x) && near(kept.loose_y, asked.loose_y) &&
           near(kept.loose_roll, asked.loose_roll);
  }
  static bool same_pair(const Pair& kept, const RoomCase& one, const RoomCase& other) noexcept {
    return same_case(kept.one, one) && same_case(kept.other, other) &&
           near(kept.other.centre_x - kept.one.centre_x, other.centre_x - one.centre_x) &&
           near(kept.other.centre_y - kept.one.centre_y, other.centre_y - one.centre_y);
  }
  static constexpr std::size_t kKept = 32;
  std::array<Pair, kKept> pairs_{};
  std::size_t count_ = 0;
  std::size_t next_ = 0;
};

}  // namespace

void motion_room(std::span<const RoomCase> cases, std::span<float> shares) noexcept {
  const std::size_t count = std::min(cases.size(), shares.size());
  std::fill_n(shares.begin(), count, 1.0F);
  Found found;
  for (std::size_t one = 0; one < count; ++one) {
    for (std::size_t other = one + 1; other < count; ++other) {
      if (beyond_reach(cases[one], cases[other])) {
        continue;
      }
      float room = found.find(cases[one], cases[other]);
      if (room < 0.0F) {
        room = pair_room(cases[one], cases[other]);
        found.keep(cases[one], cases[other], room);
      }
      shares[one] = std::min(shares[one], room);
      shares[other] = std::min(shares[other], room);
    }
  }
  for (float& share : shares.first(count)) {
    share = share < kLeastRoom ? 0.0F : share;
  }
}

bool cases_apart(const RoomCase& one, const CasePose& one_pose, const RoomCase& other,
                 const CasePose& other_pose, float clearance) noexcept {
  return apart(slab_of(one, one_pose, 0.0F, 0.0F), slab_of(other, other_pose, 0.0F, 0.0F), clearance);
}

}  // namespace foc::video::layout
