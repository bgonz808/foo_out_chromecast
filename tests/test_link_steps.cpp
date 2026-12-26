// The link's stride (core/video/stream/link_steps.h), on a model of a cast: a device that reads
// ahead in bytes and stops to buffer when it runs dry, a link of a given capacity, a stream whose
// weight falls with the stride as measured (far less than in proportion at a constant bitrate), made
// at most a few seconds ahead of the device. What the device holds and what is made keep the weight
// they were made at: after a step it plays the frames from before it, and reads as they make room.
// Raised when the link delivers less than real time, at once to a stride that fits, not for this
// side's own slowness nor a pause; back to every frame once the link has room.
#include <algorithm>
#include <cstdint>
#include <deque>
#include <utility>
#include <vector>

#include "core/video/stream/link_steps.h"
#include "testing.h"

namespace {

using foc::video::LinkSteps;
using Why = LinkSteps::Why;

constexpr std::uint32_t kRate = 48'000;
constexpr double kWeight = 1'200'000.0;  // bytes a second of the stream at every frame (9.6 Mbit/s)
constexpr double kReadAhead = 2.5e6;     // bytes the device holds at most (the mock's)
constexpr double kMadeAhead = 3.0;       // seconds of the stream made ahead of the device at most

// A second of the stream at a stride: a quarter of it the sound and what does not shrink, the rest
// shared by the new pictures (1 in 2: 0.63; 1 in 4: 0.44; 1 in 10: 0.33 - as measured, roughly).
double weight_at(std::uint32_t stride) {
  return kWeight * (0.25 + (0.75 / static_cast<double>(stride)));
}

// Seconds of the stream at a weight (bytes a second).
struct Piece {
  double seconds = 0.0;
  double weight = 0.0;
};
using Pieces = std::deque<Piece>;

double seconds_in(const Pieces& pieces) {
  double seconds = 0.0;
  for (const Piece& piece : pieces) {
    seconds += piece.seconds;
  }
  return seconds;
}
double bytes_in(const Pieces& pieces) {
  double bytes = 0.0;
  for (const Piece& piece : pieces) {
    bytes += piece.seconds * piece.weight;
  }
  return bytes;
}
// Takes up to `seconds` (or `bytes`) off the front of `from`, onto `to` if given.
void take(Pieces& from, double seconds, double bytes, Pieces* to) {
  constexpr double kNothing = 1e-9;
  while (!from.empty() && seconds > kNothing && bytes > kNothing) {
    Piece& front = from.front();
    const double taken = std::min({front.seconds, seconds, bytes / front.weight});
    if (to != nullptr) {
      to->push_back({.seconds = taken, .weight = front.weight});
    }
    front.seconds -= taken;
    seconds -= taken;
    bytes -= taken * front.weight;
    if (front.seconds <= kNothing) {
      from.pop_front();
    }
  }
}

struct Cast {
  LinkSteps steps;
  double capacity = 2 * kWeight;  // bytes a second the link carries at most
  double made_ahead = kMadeAhead;
  bool paused = false;
  Pieces made;          // made, not yet sent
  Pieces held;          // sent (and delivered: no send buffer here), not yet played
  double sent = 0.0;    // seconds of the stream sent
  double played = 0.0;  // seconds the device has played
  double bytes = 0.0;
  double ours_ms = 0.0;
  std::uint32_t stalls = 0;
  bool stalled = false;
  std::uint64_t at_ms = 0;

  Why second() {
    constexpr double kHuge = 1e18;
    if (const double more = played + made_ahead - sent - seconds_in(made); more > 0.0) {
      made.push_back({.seconds = more, .weight = weight_at(steps.stride())});
    }
    const double room = std::max(0.0, kReadAhead - bytes_in(held));
    const double can = paused ? 0.0 : std::min(capacity, room);
    if (!paused && bytes_in(made) < can) {
      ours_ms += 1000.0;  // nothing more of ours to send: this side was the limit
    }
    const double made_before = bytes_in(made);
    const double held_before = seconds_in(held);
    take(made, kHuge, can, &held);
    bytes += made_before - bytes_in(made);
    sent += seconds_in(held) - held_before;
    at_ms += 1000;
    if (!paused) {
      const double lead = seconds_in(held);
      if (stalled && lead >= 2.0) {
        stalled = false;
      } else if (!stalled && lead < 1.0) {
        stalled = true;
        ++stalls;
      }
      if (!stalled) {
        take(held, 1.0, kHuge, nullptr);
        played += 1.0;
      }
    }
    return steps.second({.at_ms = at_ms,
                         .sent_bytes = static_cast<std::uint64_t>(bytes),
                         .sent_sound = static_cast<std::uint64_t>(sent * kRate),
                         .delivered_bytes = static_cast<std::uint64_t>(bytes),
                         .played_sound = static_cast<std::uint64_t>(played * kRate),
                         .ours_ms = static_cast<std::uint64_t>(ours_ms),
                         .stalls = stalls,
                         .sample_rate = kRate});
  }
  // The seconds run, and how many were each why.
  struct Tally {
    int shorts = 0;
    int rooms = 0;
  };
  Tally run(int seconds) {
    Tally tally;
    for (int second = 0; second < seconds; ++second) {
      const Why why = this->second();
      tally.shorts += why == Why::Short ? 1 : 0;
      tally.rooms += why == Why::Room ? 1 : 0;
    }
    return tally;
  }
};

// A link with room: every frame new, however long.
FOC_TEST(a_link_with_room_leaves_every_frame_new) {
  Cast cast;
  for (int second = 0; second < 300; ++second) {
    FOC_CHECK(cast.second() == Why::None);
  }
  FOC_CHECK(cast.steps.stride() == 1);
  FOC_CHECK(cast.stalls == 0);
  FOC_CHECK(cast.steps.share_percent() >= LinkSteps::kRoomPercent);
}

// The link carries two thirds of the stream: fewer new pictures within seconds, and the sound goes
// on. Each step back down to every frame is a try - on a link still short it costs a stop (the
// device holds ~2 s of the heavier stream by the time the shortfall shows) - and the tries get rarer.
FOC_TEST(a_short_link_takes_fewer_new_pictures_and_the_sound_goes_on) {
  Cast cast;
  cast.run(20);
  cast.capacity = kWeight * 2 / 3;
  int raised_after = 0;
  for (int second = 1; second <= 20 && cast.steps.stride() == 1; ++second) {
    (void)cast.second();
    raised_after = second;
  }
  FOC_CHECK(cast.steps.stride() >= 2);
  FOC_CHECK(raised_after <= 5);
  FOC_CHECK(cast.steps.carried_kbps() > 0 && cast.steps.stream_kbps() > cast.steps.carried_kbps());
  std::vector<int> tries;  // (steps down to every frame)
  for (int second = 0; second < 300; ++second) {
    if (cast.second() == Why::Room && cast.steps.stride() == 1) {
      tries.push_back(second);
    }
  }
  FOC_CHECK(!tries.empty() && tries.size() <= 3);
  FOC_CHECK(std::cmp_greater_equal(tries.front(), LinkSteps::kFitHold));
  FOC_CHECK(tries.size() < 3 || tries.at(2) - tries.at(1) > tries.at(1) - tries.at(0));
  FOC_CHECK(cast.stalls <= 1 + tries.size());  // (the first, as the link fell short)
  FOC_CHECK(cast.played > 310.0);              // of 320 s: the sound went on
}

// The link opens again: back to every frame.
FOC_TEST(a_link_with_room_again_comes_back_to_every_frame) {
  Cast cast;
  cast.run(10);
  cast.capacity = kWeight / 2;
  cast.run(60);
  FOC_CHECK(cast.steps.stride() >= 2);
  cast.capacity = 2 * kWeight;
  const std::uint32_t stalls = cast.stalls;
  int seconds = 0;
  int shorts = 0;  // (a step down is not taken back while the device plays what it held)
  while (cast.steps.stride() > 1 && seconds < 400) {
    shorts += cast.second() == Why::Short ? 1 : 0;
    ++seconds;
  }
  FOC_CHECK(cast.steps.stride() == 1);
  FOC_CHECK(std::cmp_greater_equal(seconds, LinkSteps::kFirstCalm));
  FOC_CHECK(shorts == 0);
  FOC_CHECK(cast.run(120).shorts == 0);
  FOC_CHECK(cast.stalls == stalls);
}

// The device catching up after a step up carries more than the lighter stream - not as much as
// the heavier one it came from: held there, not stepped back down into the same shortfall.
FOC_TEST(a_catch_up_is_not_room_for_the_heavier_stream) {
  Cast cast;
  cast.run(20);
  cast.capacity = kWeight * 4 / 5;  // (between the weights at 1 in 2 and every frame)
  for (int second = 0; second < 20 && cast.steps.stride() == 1; ++second) {
    (void)cast.second();
  }
  FOC_CHECK(cast.steps.stride() == 2);
  const Cast::Tally held = cast.run(static_cast<int>(LinkSteps::kFitHold));
  FOC_CHECK(held.rooms == 0 && cast.steps.stride() == 2);
}

// Short: at once to a stride whose stream fits the link, and held there - nothing more taken off,
// no step down into the same shortfall. (The first stop, as the link falls short, comes before it
// shows: the device holds ~2 s of the heavier stream. At a third, one more while the frames made
// before the raise are sent: they weigh what they weighed, three times their time on that link.)
FOC_TEST(a_short_link_is_raised_at_once_to_a_stride_that_fits) {
  for (const double share : {2.0 / 3.0, 1.0 / 3.0}) {
    Cast cast;
    cast.run(20);
    cast.capacity = kWeight * share;
    const std::uint32_t stalls = cast.stalls;
    Why why = Why::None;
    for (int second = 0; second < 10 && why != Why::Short; ++second) {
      why = cast.second();
    }
    FOC_CHECK(why == Why::Short && weight_at(cast.steps.stride()) <= cast.capacity);
    const Cast::Tally then = cast.run(static_cast<int>(LinkSteps::kFitHold));
    FOC_CHECK(then.shorts == 0);
    FOC_CHECK(cast.stalls <= stalls + (share < 0.5 ? 2 : 1));
    FOC_CHECK(weight_at(cast.steps.stride()) <= cast.capacity);
  }
}

// An outage (nothing carried): four times the stride at most, and back to every frame after it.
FOC_TEST(an_outage_takes_four_times_the_stride_at_most) {
  Cast cast;
  cast.run(20);
  cast.capacity = 0.0;
  const Cast::Tally out = cast.run(10);
  FOC_CHECK(out.shorts == 1 && cast.steps.stride() == LinkSteps::kMostRaise);
  cast.capacity = 2 * kWeight;
  int seconds = 0;
  while (cast.steps.stride() > 1 && seconds < 200) {
    (void)cast.second();
    ++seconds;
  }
  FOC_CHECK(cast.steps.stride() == 1);
}

// While the link is short, the stream sent reads lighter than it is (the device's need slows, its
// pictures are made late and the sound goes on without them): what it weighs is not learned then -
// the raise is sized on what it weighed with the link keeping up.
FOC_TEST(a_stream_thinned_by_a_short_link_is_not_its_weight) {
  LinkSteps steps;
  std::uint64_t at = 0;
  std::uint64_t sent = 0;
  std::uint64_t bytes = 0;
  std::uint64_t played = 0;
  // A second: `delivered` s of the stream at `weight` bytes a second of it; the device plays one.
  const auto second = [&](double delivered, double weight) {
    at += 1000;
    sent += static_cast<std::uint64_t>(delivered * kRate);
    bytes += static_cast<std::uint64_t>(delivered * weight);
    played += kRate;
    return steps.second({.at_ms = at,
                         .sent_bytes = bytes,
                         .sent_sound = sent,
                         .delivered_bytes = bytes,
                         .played_sound = played,
                         .ours_ms = 0,
                         .stalls = 0,
                         .sample_rate = kRate});
  };
  for (int tick = 0; tick < 10; ++tick) {
    (void)second(1.0, kWeight);
  }
  // A link of a third of the stream: half its pictures left out, so it reads half as heavy.
  Why why = Why::None;
  for (int tick = 0; tick < 10 && why != Why::Short; ++tick) {
    why = second(2.0 / 3.0, kWeight / 2);
  }
  // Sized on what it weighed with the link keeping up: 1 in 8 (on what it reads short, 1 in 5).
  FOC_CHECK(why == Why::Short && steps.stride() >= 6);
}

// This side the slow one (the encoder behind, nothing more to send): the device stops, but the link
// is not short and the link's stride stays (stride_steps.h answers the encoder).
FOC_TEST(a_slow_encoder_is_not_a_short_link) {
  Cast cast;
  cast.run(20);
  cast.made_ahead = 0.6;  // made too slowly to keep the device's lead
  cast.run(60);
  FOC_CHECK(cast.stalls > 0);
  FOC_CHECK(cast.steps.stride() == 1);
}

// A pause: the device reads nothing, and that is not the link - nor are its seconds after it.
FOC_TEST(a_pause_is_not_a_short_link) {
  Cast cast;
  cast.run(20);
  cast.paused = true;
  cast.run(60);
  cast.paused = false;
  cast.run(60);
  FOC_CHECK(cast.steps.stride() == 1);
  FOC_CHECK(cast.stalls == 0);
}

// Never past kMostStride, however short.
FOC_TEST(a_link_stride_stops_at_its_most) {
  Cast cast;
  cast.run(10);
  cast.capacity = kWeight / 20;
  cast.run(200);
  FOC_CHECK(cast.steps.stride() == LinkSteps::kMostStride);
}

// After a step the device gets the heavier frames made before it for a while: judged by what the
// new stride's frames will weigh, not raised again on the heavier ones nor lowered on a prediction -
// and raised again once its own frames, measured, are still too heavy.
FOC_TEST(a_raised_stride_is_judged_by_its_frames) {
  LinkSteps steps;
  std::uint64_t at = 0;
  std::uint64_t sent = 0;
  std::uint64_t bytes = 0;
  std::uint64_t played = 0;
  // A second: the link delivers 0.7 s of the stream (as heavy as before); the device plays one.
  const auto second = [&] {
    constexpr double kDelivered = 0.7;
    at += 1000;
    sent += static_cast<std::uint64_t>(kDelivered * kRate);
    bytes += static_cast<std::uint64_t>(kDelivered * kWeight);
    played += kRate;
    return steps.second({.at_ms = at,
                         .sent_bytes = bytes,
                         .sent_sound = sent,
                         .delivered_bytes = bytes,
                         .played_sound = played,
                         .ours_ms = 0,
                         .stalls = 0,
                         .sample_rate = kRate});
  };
  Why why = Why::None;
  for (int tick = 0; tick < 10 && why != Why::Short; ++tick) {
    why = second();
  }
  FOC_CHECK(why == Why::Short && steps.stride() == 3);  // (1 in 3 weighs ~47% by the first share)
  // Still 70% of real time, the heavier frames still going: neither raised nor lowered meanwhile.
  for (int tick = 0; tick < 5; ++tick) {
    FOC_CHECK(second() == Why::None);
  }
  FOC_CHECK(steps.stride() == 3);
  // Its own frames as heavy: raised again.
  why = Why::None;
  for (int tick = 0; tick < 10 && why != Why::Short; ++tick) {
    why = second();
  }
  FOC_CHECK(why == Why::Short && steps.stride() > 3);
}

// What the link carried and what the stream needs, for the telling; a new connection's counts
// beginning again are not a link that went back.
FOC_TEST(a_links_figures_are_bytes_carried_and_needed) {
  LinkSteps steps;
  std::uint64_t played = 0;
  for (std::uint64_t tick = 1; tick <= 6; ++tick) {
    played += kRate;
    (void)steps.second({.at_ms = tick * 1000,
                        .sent_bytes = tick * 1'250'000,
                        .sent_sound = tick * kRate,
                        .delivered_bytes = tick * 1'250'000,
                        .played_sound = played,
                        .ours_ms = 0,
                        .stalls = 0,
                        .sample_rate = kRate});
  }
  FOC_CHECK(steps.carried_kbps() == 10'000 && steps.stream_kbps() == 10'000 && steps.share_percent() == 100);
  played += kRate;
  FOC_CHECK(steps.second({.at_ms = 7000,
                          .sent_bytes = 100,
                          .sent_sound = 10,
                          .delivered_bytes = 100,
                          .played_sound = played,
                          .ours_ms = 0,
                          .stalls = 0,
                          .sample_rate = kRate}) == Why::None);
  FOC_CHECK(steps.stride() == 1);
}

}  // namespace
