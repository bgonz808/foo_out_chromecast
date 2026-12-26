#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "core/memory/byte_ring.h"
#include "core/pcm_stream.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/package/av_muxer.h"
#include "core/video/stream/video_frames.h"
#include "testing.h"

namespace {

using foc::video::AvMuxer;
using foc::video::EncodedFrame;
using foc::video::VideoFrames;
using std::chrono::milliseconds;

// A frame as an encoder hands it over: parameter sets and a picture for a keyframe,
// a picture alone otherwise. The contents are nonsense; only the shape matters here.
EncodedFrame frame(std::uint64_t number, bool key) {
  EncodedFrame made;
  made.number = number;
  made.key = key;
  std::vector<std::byte> bytes;
  const auto unit = [&bytes](std::initializer_list<int> values) {
    for (const int value : {0, 0, 1}) {
      bytes.push_back(static_cast<std::byte>(value));
    }
    for (const int value : values) {
      bytes.push_back(static_cast<std::byte>(value));
    }
  };
  if (key) {
    unit({0x67, 0x64, 0x00, 0x2A, 0xAC});
    unit({0x68, 0xEE, 0x3C});
    unit({0x65, 0x11, 0x22, 0x33});
  } else {
    unit({0x41, 0x44, 0x55});
  }
  made.bytes = foc::RingBytes(std::move(bytes));
  return made;
}

// Frames `from` up to `until`, a keyframe every `key_every`.
void push_frames(VideoFrames& video, std::uint64_t from, std::uint64_t until, std::uint64_t key_every) {
  for (std::uint64_t number = from; number < until; ++number) {
    video.push(frame(number, number % key_every == 0));
  }
}

// Silence: `frames` frames of 16-bit stereo.
std::vector<std::byte> silence(std::size_t frames) {
  return std::vector<std::byte>(frames * 4);
}

std::size_t count_of(const std::vector<std::byte>& data, std::string_view type) {
  std::size_t found = 0;
  for (std::size_t at = 0; at + type.size() <= data.size(); ++at) {
    bool same = true;
    for (std::size_t index = 0; index < type.size() && same; ++index) {
      same = data.at(at + index) == static_cast<std::byte>(type.at(index));
    }
    found += same ? 1 : 0;
  }
  return found;
}

constexpr foc::PcmFormat kCd{.sample_rate = 44100, .channels = 2, .bits_per_sample = 16};
constexpr std::size_t kBlock = 4096;
constexpr std::size_t kBlocksPerFragment = 11;  // the whole blocks nearest to a second at 44.1 kHz

// The stream's description needs a keyframe first; once one has passed it describes
// both tracks.
FOC_TEST(av_muxer_needs_a_keyframe_for_its_header) {
  VideoFrames video(1920, 1080, 60, 600);
  AvMuxer muxer(kCd, video, 0);
  FOC_CHECK(muxer.header(milliseconds(0)).empty());
  video.push(frame(0, true));
  const std::vector<std::byte> header = muxer.header(milliseconds(0));
  FOC_CHECK(!header.empty());
  FOC_CHECK(count_of(header, "avcC") == 1 && count_of(header, "dfLa") == 1 && count_of(header, "trak") == 2);
}

// A fragment goes out for each second or so of sound, with the video frames that
// belong before its end; the rest of the sound goes out at the finish.
FOC_TEST(av_muxer_pairs_sound_with_its_frames) {
  VideoFrames video(1920, 1080, 60, 600);
  push_frames(video, 0, 120, 120);
  AvMuxer muxer(kCd, video, 0);
  std::vector<std::byte> out;
  muxer.add(silence((kBlock * kBlocksPerFragment) - 1), milliseconds(0), out);
  FOC_CHECK(out.empty() && muxer.fragments() == 0);  // one frame short of a fragment
  muxer.add(silence(1), milliseconds(0), out);
  FOC_CHECK(muxer.fragments() == 1 && count_of(out, "moof") == 1 && count_of(out, "traf") == 2);
  // 45056 frames of sound end at 1.0217 s: frames 0..61 belong before that.
  FOC_CHECK(muxer.video_frames_written() == 62 && muxer.video_frames_skipped() == 0);

  // Half a block more, then the end: a second fragment with the remaining sound and
  // the frames up to its end (47104 frames = 1.068 s: frames 62, 63, 64).
  out.clear();
  muxer.add(silence(kBlock / 2), milliseconds(0), out);
  FOC_CHECK(out.empty());
  muxer.finish(std::chrono::milliseconds(0), out);
  FOC_CHECK(muxer.fragments() == 2 && count_of(out, "moof") == 1);
  FOC_CHECK(muxer.video_frames_written() == 65);
}

// The sound shed: its blocks are short, and a fragment is still the whole blocks nearest a second.
FOC_TEST(av_muxer_a_shed_sound_goes_in_short_blocks) {
  constexpr std::size_t kShort = foc::FlacEncoder::kShortBlockSize;
  VideoFrames video(1920, 1080, 60, 600);
  push_frames(video, 0, 120, 120);
  AvMuxer muxer(kCd, video, 0, {.keep_bits = 12});
  FOC_CHECK(!muxer.header(milliseconds(0)).empty());
  std::vector<std::byte> out;
  // A fragment of 88 short blocks, the 11 long ones' span (not the 86 nearest a second).
  muxer.add(silence((kBlock * kBlocksPerFragment) - kShort), milliseconds(0), out);
  FOC_CHECK(out.empty() && muxer.fragments() == 0);
  muxer.add(silence(kShort), milliseconds(0), out);
  FOC_CHECK(muxer.fragments() == 1 && muxer.sent_ends().sound == kBlock * kBlocksPerFragment);
}

// Short blocks or long, a stream is cut in the same fragments, a start's small ones too: cut by
// the short blocks' own count, they were 30% longer, and the TV stopped more often 6-7 s in.
FOC_TEST(av_muxer_short_blocks_are_cut_like_long_ones) {
  constexpr std::size_t kShort = foc::FlacEncoder::kShortBlockSize;
  VideoFrames long_video(1920, 1080, 60, 2000);
  VideoFrames short_video(1920, 1080, 60, 2000);
  for (VideoFrames* video : {&long_video, &short_video}) {
    push_frames(*video, 0, 900, 120);
    video->decided(900);
  }
  AvMuxer long_blocks(kCd, long_video, 0);
  AvMuxer short_blocks(kCd, short_video, 0, {.keep_bits = 12});
  long_blocks.short_fragments();
  short_blocks.short_fragments();
  std::vector<std::byte> out;
  bool same = true;
  for (std::size_t step = 0; step < (kBlock / kShort) * 75;
       ++step) {  // (75 long blocks: past the start's quarters and into the halves)
    long_blocks.add(silence(kShort), milliseconds(0), out);
    short_blocks.add(silence(kShort), milliseconds(0), out);
    same = same && long_blocks.fragments() == short_blocks.fragments() &&
           long_blocks.sent_ends().sound == short_blocks.sent_ends().sound;
  }
  FOC_CHECK(same && long_blocks.fragments() == 26);
}

// When the picture is late, the sound goes out without it; when frames have been
// lost, the picture resumes at the next keyframe and not before.
FOC_TEST(av_muxer_never_lets_the_picture_hold_up_the_sound) {
  VideoFrames video(1920, 1080, 60, 600);
  video.push(frame(0, true));  // the header needs it; nothing else has arrived
  AvMuxer muxer(kCd, video, 0);
  std::vector<std::byte> out;
  muxer.add(silence(kBlock * kBlocksPerFragment), milliseconds(0), out);
  FOC_CHECK(muxer.fragments() == 1 && muxer.video_frames_written() == 1);
  FOC_CHECK(count_of(out, "traf") == 2);
  // The sound went on without it: the picture ends after frame 0, at 735 frames of the sound.
  FOC_CHECK(muxer.sent_ends().sound == kBlock * kBlocksPerFragment);
  FOC_CHECK(muxer.sent_ends().picture == 735);

  // Frames lost on the way (a queue that had to drop them): what follows the loss is
  // left out until the next keyframe. Here the queue keeps 10 frames: 1..189 arrive, all
  // but the last 10 are dropped, and 180 is marked as following a loss.
  out.clear();
  VideoFrames small(1920, 1080, 60, 10);
  small.push(frame(0, true));
  AvMuxer lossy(kCd, small, 0);
  lossy.add(silence(kBlock * kBlocksPerFragment), milliseconds(0), out);
  push_frames(small, 1, 186, 1000);
  small.push(frame(186, true));
  push_frames(small, 187, 190, 1000);
  out.clear();
  lossy.add(silence(kBlock * kBlocksPerFragment * 3), milliseconds(0), out);
  FOC_CHECK(lossy.video_frames_skipped() == 6);      // 180..185: after the loss, before the keyframe
  FOC_CHECK(lossy.video_frames_written() == 1 + 4);  // 0, then 186..189

  // A fragment with no usable picture at all still carries its sound.
  VideoFrames none(1920, 1080, 60, 600);
  none.push(frame(0, true));
  AvMuxer sound_only(kCd, none, std::uint64_t{44100} * 5);  // starts five seconds in: frame 0 is from before
  out.clear();
  sound_only.add(silence(kBlock * kBlocksPerFragment), milliseconds(0), out);
  FOC_CHECK(sound_only.fragments() == 1 && count_of(out, "traf") == 1);
  FOC_CHECK(sound_only.video_frames_written() == 0 && sound_only.video_frames_skipped() == 1);
}

// A connection that starts part-way through the audio starts its picture at the
// first keyframe from there on.
// A picture that did not change is not sent again: the frame before stays on screen
// through the holds, and up to the end of the fragment once everything is decided.
FOC_TEST(av_muxer_stretches_the_picture_over_holds) {
  VideoFrames video(1920, 1080, 60, 600);
  video.push(frame(0, true));
  video.push(frame(10, false));
  video.push(frame(40, false));
  video.decided(200);  // everything up to 200 is decided: the rest are holds
  AvMuxer muxer(kCd, video, 0);
  std::vector<std::byte> out;
  muxer.add(silence(kBlock * kBlocksPerFragment), milliseconds(0), out);
  // Three pictures for frames 0..61: 0 lasts 10 frames, 10 lasts 30, 40 lasts to the end.
  FOC_CHECK(muxer.video_frames_written() == 3 && muxer.video_frames_skipped() == 0);
  // The holds carry it to the sound's end (frame 62 begins at 45570 frames of the sound).
  FOC_CHECK(muxer.sent_ends().picture.value_or(0) >= muxer.sent_ends().sound);
  const std::size_t run = count_of(out, "trun");
  FOC_CHECK(run == 2);
  // The next fragment has no new picture of its own until frame 90: it starts with the
  // picture at 90 shown from frame 62 on, so that the picture has no gap.
  video.push(frame(90, false));
  out.clear();
  muxer.add(silence(kBlock * kBlocksPerFragment), milliseconds(0), out);
  FOC_CHECK(muxer.video_frames_written() == 4);
}

// With short_fragments(), the fragments of the stream's first three seconds are a quarter
// of the usual one, the rest half: at a start the device gets what it can use sooner, and
// the picture's first frames in pieces (when the first seconds went out as one-second
// fragments, one of them was 1.8 MB and half a second on its way: the device was told to
// play before it had it, and stalled); later a slow link has longer to bring each one.
FOC_TEST(av_muxer_starts_with_small_fragments) {
  VideoFrames video(1920, 1080, 60, 2000);
  push_frames(video, 0, 900, 120);
  video.decided(900);
  AvMuxer muxer(kCd, video, 0);
  muxer.short_fragments();
  std::vector<std::byte> out;
  // Three seconds are 32.3 blocks: 2 blocks a fragment (a quarter of 11) while the
  // sound written is within them - 16 fragments, to block 32.
  muxer.add(silence(kBlock * std::size_t{2}), milliseconds(0), out);
  FOC_CHECK(muxer.fragments() == 1);
  muxer.add(silence(kBlock * std::size_t{30}), milliseconds(0), out);
  FOC_CHECK(muxer.fragments() == 16);
  // Then 4 blocks a fragment (half): at blocks 36, 40 ... 64, and on.
  muxer.add(silence(kBlock * std::size_t{3}), milliseconds(0), out);
  FOC_CHECK(muxer.fragments() == 16);
  muxer.add(silence(kBlock * std::size_t{1}), milliseconds(0), out);
  FOC_CHECK(muxer.fragments() == 17);
  muxer.add(silence(kBlock * std::size_t{28}), milliseconds(0), out);
  FOC_CHECK(muxer.fragments() == 24);
  // Still 4 past six seconds (where they went to the usual 11 until 2026-12-25).
  muxer.add(silence(kBlock * std::size_t{3}), milliseconds(0), out);
  FOC_CHECK(muxer.fragments() == 24);
  muxer.add(silence(kBlock * std::size_t{1}), milliseconds(0), out);
  FOC_CHECK(muxer.fragments() == 25);
  muxer.add(silence(kBlock * std::size_t{40}), milliseconds(0), out);
  FOC_CHECK(muxer.fragments() == 35);
  FOC_CHECK(count_of(out, "trun") == std::size_t{70});  // sound and picture in each of the 35
}

// At a start - and only there - a fragment waits a moment for its frames: the sound
// comes in a rush then and the picture is made behind it, and nothing plays yet. Later
// the sound never waits (av_muxer_never_lets_the_picture_hold_up_the_sound).
FOC_TEST(av_muxer_waits_a_moment_for_its_frames_only_at_a_start) {
  using Clock = std::chrono::steady_clock;
  constexpr auto kLate = milliseconds(40);
  {
    VideoFrames video(1920, 1080, 60, 600);
    video.push(frame(0, true));
    AvMuxer muxer(kCd, video, 0);
    muxer.short_fragments();
    // The frames of the first fragment (0.19 s: frames 0..11) come a little late.
    std::thread late([&video, kLate] {
      std::this_thread::sleep_for(kLate);
      push_frames(video, 1, 12, 1000);
      video.decided(12);
    });
    std::vector<std::byte> out;
    muxer.add(silence(kBlock * 2), milliseconds(0), out);
    late.join();
    FOC_CHECK(muxer.fragments() == 1);
    FOC_CHECK(muxer.video_frames_written() == 12);  // it waited for them
  }
  {
    // A picture that does not come at all holds a start's fragment for that moment and
    // no longer: the sound goes on without it.
    VideoFrames video(1920, 1080, 60, 600);
    video.push(frame(0, true));
    AvMuxer muxer(kCd, video, 0);
    muxer.short_fragments();
    std::vector<std::byte> out;
    const Clock::time_point began = Clock::now();
    muxer.add(silence(kBlock * 2), milliseconds(0), out);
    const auto took = std::chrono::duration_cast<milliseconds>(Clock::now() - began);
    FOC_CHECK(muxer.fragments() == 1 && muxer.video_frames_written() == 1);
    FOC_CHECK(took >= milliseconds(100) && took < milliseconds(600));
  }
  {
    // Not a start (no short_fragments()): no wait at all.
    VideoFrames video(1920, 1080, 60, 600);
    video.push(frame(0, true));
    AvMuxer muxer(kCd, video, 0);
    std::vector<std::byte> out;
    const Clock::time_point began = Clock::now();
    muxer.add(silence(kBlock * kBlocksPerFragment), milliseconds(0), out);
    FOC_CHECK(std::chrono::duration_cast<milliseconds>(Clock::now() - began) < milliseconds(60));
    FOC_CHECK(muxer.fragments() == 1);
  }
}

FOC_TEST(av_muxer_starts_part_way_at_a_keyframe) {
  VideoFrames video(1920, 1080, 60, 600);
  push_frames(video, 0, 400, 120);   // keyframes at 0, 120, 240, 360
  AvMuxer muxer(kCd, video, 44100);  // one second in: frame 60 onwards
  std::vector<std::byte> out;
  muxer.add(silence(kBlock * kBlocksPerFragment), milliseconds(0), out);
  // Sound up to 89156 frames = 2.0217 s: frames before 122. 0..59 are from before
  // the start; 60..119 wait for a keyframe; 120 and 121 are written.
  FOC_CHECK(muxer.video_frames_written() == 2 && muxer.video_frames_skipped() == 120);
}

// The queue keeps a bounded number of frames, counts what it had to drop, and stops
// making takers wait once it has ended.
FOC_TEST(video_frames_are_bounded_and_end) {
  VideoFrames video(640, 360, 30, 10);
  push_frames(video, 0, 25, 5);
  FOC_CHECK(video.pushed() == 25 && video.dropped() == 15);
  std::vector<EncodedFrame> taken;
  video.take_before(20, milliseconds(0), taken);
  FOC_CHECK(taken.size() == 5 && taken.front().number == 15 && taken.back().number == 19);
  taken.clear();
  video.end();
  video.take_before(1000, milliseconds(60000), taken);  // returns at once: nothing more will come
  FOC_CHECK(taken.size() == 5 && taken.back().number == 24);
  foc::video::VideoParameters parameters;
  FOC_CHECK(video.parameters(milliseconds(0), parameters) && parameters.complete());
}

// The frames' memory goes round: frames are written one after another into the
// encoder's ring, and a frame written into a fragment, or dropped because nobody took
// it, lets its room go to the frames after it - once warm, sending makes no new memory
// for frames at all, and none is held past the stream.
FOC_TEST(video_frames_let_their_ring_room_go) {
  const auto ring = std::make_shared<foc::ByteRing>(
      foc::ByteRing::Limits{.first = 4096, .most = 1U << 20U, .places = 700, .calm = {}});
  const auto in_ring = [&ring](std::uint64_t number, bool key) {
    EncodedFrame made = frame(number, key);
    made.bytes = ring->copy(made.bytes.view());
    FOC_CHECK(made.bytes.in_ring());
    return made;
  };
  // Dropped: a queue of 10 given 15 drops 5; their room is let go as they are.
  {
    VideoFrames small(1920, 1080, 60, 10, foc::video::Codec::H264);
    for (std::uint64_t number = 0; number < 15; ++number) {
      small.push(in_ring(number, number % 60 == 0));
    }
    FOC_CHECK(small.dropped() == 5 && ring->figures().blocks == 1);
  }
  ring->let_go_all();

  // Written: what a fragment took is let go, and the frames of the next second go into
  // the same block. Frames are made as the sound goes (about 61.3 a fragment), one ahead
  // of it.
  VideoFrames video(1920, 1080, 60, 600, foc::video::Codec::H264);
  video.push(in_ring(0, true));
  AvMuxer muxer(kCd, video, 0);
  std::vector<std::byte> out;
  std::uint64_t next = 1;
  const auto second = [&](std::uint64_t fragment) {
    const std::uint64_t ends =
        ((fragment * kBlock * kBlocksPerFragment * 60) + kCd.sample_rate - 1) / kCd.sample_rate;
    for (; next <= ends; ++next) {
      video.push(in_ring(next, next % 60 == 0));
    }
    muxer.add(silence(kBlock * kBlocksPerFragment), milliseconds(0), out);
    out.clear();
  };
  second(1);
  const foc::ByteRing::Figures warm = ring->figures();
  for (std::uint64_t fragment = 2; fragment <= 6; ++fragment) {
    second(fragment);
  }
  const foc::ByteRing::Figures figures = ring->figures();
  FOC_CHECK(figures.blocks == warm.blocks);  // not one new block after the first second
  FOC_CHECK(figures.pieces > warm.pieces + 300 && figures.own == 0);
  FOC_CHECK(figures.most_in_flight < figures.block);
  FOC_CHECK(muxer.video_frames_written() > 360);

  // At the stream's end: the frames still queued are written and let go, and the ring,
  // let go, holds nothing.
  const std::uint64_t written = muxer.video_frames_written();
  video.end();
  ring->let_go_all();
  muxer.add(silence(kBlock / 2), milliseconds(0), out);
  muxer.finish(milliseconds(0), out);  // (takes the frame still queued)
  FOC_CHECK(muxer.video_frames_written() > written);
  FOC_CHECK(ring->figures().block == 0);
}

}  // namespace
