// Encoded frames matched to the pictures they came from (see frames_in_flight.h):
// in order, across a stream change, with a picture encoded for its own sake first.
#include <cstdint>
#include <optional>

#include "core/video/stream/frames_in_flight.h"
#include "testing.h"

namespace {

using foc::video::FramesInFlight;

bool is(const std::optional<FramesInFlight::Picture>& got, std::uint64_t stream, std::uint64_t number) {
  return got.has_value() && got->stream == stream && got->number == number;
}

// Frames come out in the order pictures went in, each matched to its own picture;
// held frames (numbers skipped) do not shift anything.
FOC_TEST(frames_in_flight_match_in_order) {
  FramesInFlight flight;
  flight.given(1, 0);
  flight.given(1, 5);  // frames 1..4 were held: not given to the encoder
  flight.given(1, 6);
  FOC_CHECK(is(flight.came_out(), 1, 0));
  FOC_CHECK(is(flight.came_out(), 1, 5));
  FOC_CHECK(is(flight.came_out(), 1, 6));
  FOC_CHECK(!flight.came_out().has_value());  // the encoder's own frame: not ours
}

// The blank keyframe encoded before any stream (for the parameter sets) and the frames
// of a stream that ended are told apart from the new stream's.
FOC_TEST(frames_in_flight_tell_streams_apart) {
  FramesInFlight flight;
  flight.given(0, 0);  // before any stream
  flight.given(1, 10);
  flight.given(2, 0);  // the next stream begins while 1's frame is still inside
  FOC_CHECK(is(flight.came_out(), 0, 0));
  FOC_CHECK(is(flight.came_out(), 1, 10));
  FOC_CHECK(is(flight.came_out(), 2, 0));
}

// A stream's frames are decided up to its oldest picture still inside the encoder;
// another stream's pictures do not hold it back.
FOC_TEST(frames_in_flight_decide_per_stream) {
  FramesInFlight flight;
  FOC_CHECK(flight.decided(1, 30) == 30);  // nothing inside: all made frames
  flight.given(0, 0);
  FOC_CHECK(flight.decided(1, 30) == 30);  // only another stream's picture inside
  flight.given(1, 24);
  flight.given(1, 29);
  FOC_CHECK(flight.decided(1, 30) == 24);
  (void)flight.came_out();
  (void)flight.came_out();
  FOC_CHECK(flight.decided(1, 30) == 29);
  (void)flight.came_out();
  FOC_CHECK(flight.decided(1, 30) == 30);
}

}  // namespace
