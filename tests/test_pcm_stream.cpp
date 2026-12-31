#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <thread>
#include <vector>

#include "core/pcm_stream.h"
#include "core/video/stream/video_frames.h"
#include "testing.h"

namespace {

using namespace std::chrono_literals;
using foc::PcmFormat;
using foc::PcmStream;

constexpr PcmFormat kCd{.sample_rate = 44100, .channels = 2, .bits_per_sample = 16};

int sample16(std::span<const std::byte> bytes, std::size_t index) {
  const auto low = std::to_integer<unsigned>(bytes[index * 2]);
  const auto high = std::to_integer<unsigned>(bytes[(index * 2) + 1]);
  return static_cast<std::int16_t>(static_cast<std::uint16_t>(low | (high << 8U)));
}

FOC_TEST(wav_header_describes_the_format) {
  const std::vector<std::byte> header = foc::make_wav_header(kCd);
  FOC_CHECK(header.size() == 44);
  const auto at = [&header](std::size_t index) { return std::to_integer<unsigned>(header[index]); };
  FOC_CHECK(at(0) == 'R' && at(3) == 'F' && at(8) == 'W' && at(12) == 'f' && at(36) == 'd');
  FOC_CHECK(at(20) == 1 && at(21) == 0);                          // PCM
  FOC_CHECK(at(22) == 2);                                         // channels
  FOC_CHECK(at(24) == 0x44 && at(25) == 0xAC && at(26) == 0);     // 44100
  FOC_CHECK(at(28) == 0x10 && at(29) == 0xB1 && at(30) == 0x02);  // 176400 bytes/s
  FOC_CHECK(at(32) == 4 && at(34) == 16);
  FOC_CHECK(at(40) == 0xFF && at(43) == 0xFF);  // unknown length
}

// The conversion rounds with arithmetic instead of std::lrint; it must agree with
// std::lrint everywhere, including exact halves (ties to even) and non-finite input.
FOC_TEST(float_conversion_rounds_like_lrint) {
  constexpr int kTies = 2000;
  constexpr int kRandom = 200000;
  constexpr std::uint64_t kLcgMultiplier = 6364136223846793005ULL;
  constexpr std::uint64_t kLcgIncrement = 1442695040888963407ULL;
  constexpr unsigned kLcgShift = 11;
  constexpr double kLcgScale = 0x1.0p-53;
  constexpr double kSpan = 2.2;  // a little beyond full scale on both sides
  for (const unsigned bits : {16U, 24U}) {
    const double full_scale = std::ldexp(1.0, static_cast<int>(bits) - 1);
    std::vector<double> input;
    for (int tie = -kTies; tie <= kTies; ++tie) {
      input.push_back((static_cast<double>(tie) + 0.5) / full_scale);
      input.push_back((full_scale - static_cast<double>(tie) - 0.5) / full_scale);
    }
    std::uint64_t state = bits;
    for (int index = 0; index < kRandom; ++index) {
      state = (state * kLcgMultiplier) + kLcgIncrement;
      input.push_back(((static_cast<double>(state >> kLcgShift) * kLcgScale) - 0.5) * kSpan);
    }
    input.push_back(std::numeric_limits<double>::infinity());
    input.push_back(-std::numeric_limits<double>::infinity());
    input.push_back(std::numeric_limits<double>::quiet_NaN());
    input.push_back(std::numeric_limits<double>::denorm_min());
    input.push_back(-0.0);

    std::vector<std::byte> out;
    foc::convert_float_to_pcm(std::span<const double>(input), bits, out);
    const std::size_t width = bits / 8;
    FOC_CHECK(out.size() == input.size() * width);
    std::size_t mismatches = 0;
    for (std::size_t index = 0; index < input.size(); ++index) {
      const double scaled = std::isnan(input[index])
                                ? 0.0
                                : std::clamp(input[index] * full_scale, -full_scale, full_scale - 1.0);
      const auto expected = static_cast<std::uint32_t>(static_cast<std::int32_t>(std::lrint(scaled)));
      std::uint32_t actual = 0;
      for (std::size_t byte = 0; byte < width; ++byte) {
        actual |= std::to_integer<std::uint32_t>(out[(index * width) + byte]) << (byte * 8);
      }
      const std::uint32_t mask = (std::uint32_t{1} << bits) - 1;
      mismatches += (actual == (expected & mask)) ? 0 : 1;
    }
    FOC_CHECK(mismatches == 0);
  }
}

FOC_TEST(float_conversion_scales_and_clips) {
  const std::array<float, 7> input{
      0.0F, 1.0F, -1.0F, 0.5F, 2.0F, -2.0F, std::numeric_limits<float>::quiet_NaN()};
  std::vector<std::byte> out;
  foc::convert_float_to_pcm(input, 16, out);
  FOC_CHECK(out.size() == input.size() * 2);
  FOC_CHECK(sample16(out, 0) == 0);
  FOC_CHECK(sample16(out, 1) == 32767);
  FOC_CHECK(sample16(out, 2) == -32768);
  FOC_CHECK(sample16(out, 3) == 16384);
  FOC_CHECK(sample16(out, 4) == 32767);
  FOC_CHECK(sample16(out, 5) == -32768);
  FOC_CHECK(sample16(out, 6) == 0);

  // Gain is applied in the same pass; double input works like float input.
  out.clear();
  const std::array<double, 3> halved{1.0, -1.0, 0.5};
  foc::convert_float_to_pcm(halved, 16, out, 0.5);
  FOC_CHECK(sample16(out, 0) == 16384 && sample16(out, 1) == -16384 && sample16(out, 2) == 8192);
  out.clear();
  foc::convert_float_to_pcm(halved, 16, out, 0.0);
  FOC_CHECK(sample16(out, 0) == 0 && sample16(out, 1) == 0 && sample16(out, 2) == 0);

  out.clear();
  const std::array<float, 2> full{-1.0F, 0.5F};
  foc::convert_float_to_pcm(full, 24, out);
  FOC_CHECK(out.size() == 6);
  FOC_CHECK(out[0] == std::byte{0x00} && out[1] == std::byte{0x00} && out[2] == std::byte{0x80});  // -8388608
  FOC_CHECK(out[3] == std::byte{0x00} && out[4] == std::byte{0x00} && out[5] == std::byte{0x40});  // 4194304
}

FOC_TEST(stream_delivers_what_was_written_across_wraparound) {
  PcmStream stream(kCd, {.capacity_frames = 8, .lead_frames = 0});
  const std::uint64_t reader = stream.attach_reader();
  std::vector<std::byte> out(64);
  int next = 0;
  int expected = 0;
  // Capacity 8 frames, written and read 6 at a time: wraps repeatedly.
  for (int round = 0; round < 10; ++round) {
    std::array<float, 12> block{};
    for (float& sample : block) {
      sample = static_cast<float>(next++) / 32768.0F;
    }
    FOC_CHECK(stream.write(block) == 6);
    const PcmStream::ReadResult result = stream.read(reader, out, 0ms);
    FOC_CHECK(result.status == PcmStream::ReadStatus::Data && result.count == 24);
    for (std::size_t index = 0; index < 12; ++index) {
      FOC_CHECK(sample16(out, index) == expected++);
    }
  }
  FOC_CHECK(stream.frames_written() == 60 && stream.frames_read() == 60);
}

// peek() shows audio without copying or releasing it; consume() releases it. Where
// the buffer wraps, the view comes in two pieces.
FOC_TEST(stream_peek_shows_and_consume_releases) {
  PcmStream stream(kCd, PcmStream::Options{.capacity_frames = 8, .lead_frames = 0});
  const std::uint64_t token = stream.attach_reader();
  const std::array<float, 12> six_frames{0.0F,  0.0F,  0.25F,  0.25F,  0.5F,   0.5F,
                                         -0.5F, -0.5F, -0.25F, -0.25F, 0.125F, 0.125F};
  FOC_CHECK(stream.write(six_frames) == 6);

  PcmStream::View view = stream.peek(token, 1024, 0ms);
  FOC_CHECK(view.status == PcmStream::ReadStatus::Data);
  FOC_CHECK(view.first.size() == 24 && view.second.empty());
  FOC_CHECK(sample16(view.first, 2) == 8192 && sample16(view.first, 4) == 16384);
  // Not released yet: only two of the eight frames are free, and a second look
  // shows the same audio.
  FOC_CHECK(stream.writable_frames() == 2);
  FOC_CHECK(stream.frames_read() == 0);
  FOC_CHECK(stream.peek(token, 1024, 0ms).first.data() == view.first.data());

  stream.consume(token, 16);  // four frames
  FOC_CHECK(stream.frames_read() == 4);
  FOC_CHECK(stream.writable_frames() == 6);

  // Six more frames: two fit before the end of the buffer, four wrap to its start.
  FOC_CHECK(stream.write(six_frames) == 6);
  view = stream.peek(token, 1024, 0ms);
  FOC_CHECK(view.status == PcmStream::ReadStatus::Data);
  FOC_CHECK(view.bytes() == 32);
  FOC_CHECK(view.first.size() == 16 && view.second.size() == 16);
  FOC_CHECK(sample16(view.first, 0) == -8192);   // frame 5 of the first write
  FOC_CHECK(sample16(view.second, 0) == 16384);  // frame 3 of the second
  stream.consume(token, view.bytes());
  FOC_CHECK(stream.frames_read() == 12);
  FOC_CHECK(stream.peek(token, 1024, 0ms).status == PcmStream::ReadStatus::Timeout);
}

FOC_TEST(stream_applies_backpressure) {
  PcmStream stream(kCd, {.capacity_frames = 4, .lead_frames = 0});
  FOC_CHECK(stream.writable_frames() == 4);
  const std::array<float, 12> block{};
  FOC_CHECK(stream.write(block) == 4);  // only 4 of 6 frames fit
  FOC_CHECK(stream.writable_frames() == 0);
  FOC_CHECK(stream.write(block) == 0);
}

FOC_TEST(stream_signals_end_abort_and_takeover) {
  std::vector<std::byte> out(64);
  const std::array<float, 4> block{};
  {
    PcmStream stream(kCd, {.capacity_frames = 16, .lead_frames = 0});
    const std::uint64_t reader = stream.attach_reader();
    FOC_CHECK(stream.read(reader, out, 0ms).status == PcmStream::ReadStatus::Timeout);
    FOC_CHECK(stream.write(block) == 2);
    stream.finish();
    FOC_CHECK(stream.writable_frames() == 0);
    FOC_CHECK(stream.read(reader, out, 0ms).status == PcmStream::ReadStatus::Data);  // drains first
    FOC_CHECK(stream.read(reader, out, 0ms).status == PcmStream::ReadStatus::End);
  }
  {
    PcmStream stream(kCd, {.capacity_frames = 16, .lead_frames = 0});
    FOC_CHECK(!stream.has_had_reader());
    const std::uint64_t first = stream.attach_reader();
    FOC_CHECK(stream.has_had_reader());
    FOC_CHECK(stream.write(block) == 2);
    const std::uint64_t second = stream.attach_reader();
    FOC_CHECK(!stream.reader_active(first) && stream.reader_active(second));
    FOC_CHECK(stream.read(first, out, 0ms).status == PcmStream::ReadStatus::Superseded);
    FOC_CHECK(stream.read(second, out, 0ms).status == PcmStream::ReadStatus::Data);
    stream.abort();
    FOC_CHECK(stream.read(second, out, 0ms).status == PcmStream::ReadStatus::Aborted);
    FOC_CHECK(!stream.reader_active(second));
  }
}

FOC_TEST(stream_paces_to_real_time_plus_lead) {
  // 1 kHz mono-ish: 100 frames of lead, then 1 frame per millisecond.
  const PcmFormat format{.sample_rate = 1000, .channels = 1, .bits_per_sample = 16};
  PcmStream stream(format, {.capacity_frames = 4000, .lead_frames = 100});
  const std::vector<float> block(4000, 0.0F);
  FOC_CHECK(stream.write(block) == 4000);
  const std::uint64_t reader = stream.attach_reader();
  std::vector<std::byte> out(8000);

  const auto started = std::chrono::steady_clock::now();
  std::size_t frames = 0;
  while (std::chrono::steady_clock::now() - started < 300ms) {
    const PcmStream::ReadResult result = stream.read(reader, out, 20ms);
    if (result.status == PcmStream::ReadStatus::Data) {
      frames += result.count / 2;
    }
  }
  const auto elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)
          .count();
  // Never more than lead + elapsed; and it must actually keep flowing.
  FOC_CHECK(frames <= 100 + static_cast<std::size_t>(elapsed_ms) + 1);
  FOC_CHECK(frames >= 300);

  // Suspending pacing releases everything that is buffered at once; restoring it
  // holds the stream back again until real time has caught up.
  FOC_CHECK(stream.set_pacing(false));
  FOC_CHECK(!stream.set_pacing(false));  // no change
  const std::uint64_t before_burst = stream.frames_read();
  const PcmStream::ReadResult burst = stream.read(reader, out, 20ms);
  FOC_CHECK(burst.status == PcmStream::ReadStatus::Data && burst.count / 2 >= 1000);
  FOC_CHECK(stream.frames_read() == before_burst + (burst.count / 2));
  FOC_CHECK(stream.set_pacing(true));
  FOC_CHECK(stream.read(reader, out, 20ms).status == PcmStream::ReadStatus::Timeout);

  // While paused the allowance stops growing.
  stream.set_paused(true);
  const std::uint64_t at_pause = stream.frames_read();
  std::size_t during_pause = 0;
  const auto pause_started = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - pause_started < 100ms) {
    const PcmStream::ReadResult result = stream.read(reader, out, 20ms);
    during_pause += result.status == PcmStream::ReadStatus::Data ? result.count / 2 : 0;
  }
  FOC_CHECK(during_pause <= 60);  // at most one batch that was already due
  FOC_CHECK(stream.frames_read() == at_pause + during_pause);
}

// A stall earns no read-ahead (2026-12-20): the pacing clock ran on through stalls, and after
// one the device was let hold its lead and the stall as well - 51.6 s after a 70 s stall. It
// stands still through one now, as in a pause, and a pause ended meanwhile does not start it.
FOC_TEST(stream_stall_earns_no_read_ahead) {
  using Clock = std::chrono::steady_clock;
  const PcmFormat format{.sample_rate = 1000, .channels = 1, .bits_per_sample = 16};
  PcmStream stream(format, {.capacity_frames = 4000, .lead_frames = 100});
  const std::vector<float> block(4000, 0.0F);
  FOC_CHECK(stream.write(block) == 4000);
  const auto began = Clock::now();
  const std::uint64_t reader = stream.attach_reader();
  std::vector<std::byte> out(8000);
  const auto take_all = [&] {
    while (stream.read(reader, out, 0ms).status == PcmStream::ReadStatus::Data) {
    }
  };
  take_all();  // the lead
  // The device stops mid-stream and gets nothing for 300 ms (cut off); paused and on again meanwhile.
  FOC_CHECK(stream.set_pacing(false));
  stream.set_stalled(true);
  const auto stalled = Clock::now();
  std::this_thread::sleep_for(150ms);
  stream.set_paused(true);
  stream.set_paused(false);
  std::this_thread::sleep_for(150ms);
  stream.set_stalled(false);
  const auto went_on = Clock::now();
  FOC_CHECK(stream.set_pacing(true));
  take_all();
  // What it may have now: the lead and the time paced, not the stall (300 frames more, before).
  const auto paced_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>((stalled - began) + (Clock::now() - went_on))
          .count();
  FOC_CHECK(stream.frames_read() <= 100 + static_cast<std::uint64_t>(paced_ms) + 1);
  // And the clock runs again once it plays.
  const std::uint64_t going_on = stream.frames_read();
  std::this_thread::sleep_for(150ms);
  take_all();
  FOC_CHECK(stream.frames_read() >= going_on + 100);
}

// A stream loaded paused is fetched while it is held (2026-12-20): counted from the fetch,
// the hold was read-ahead the device was let hold for as long as the stream ran (5.6 s
// ahead with a 3 s lead). Counted from its start, it is let hold the lead.
FOC_TEST(stream_paced_from_its_start_not_its_fetch) {
  using Clock = std::chrono::steady_clock;
  const PcmFormat format{.sample_rate = 1000, .channels = 1, .bits_per_sample = 16};
  PcmStream stream(format, {.capacity_frames = 4000, .lead_frames = 100});
  const std::vector<float> block(4000, 0.0F);
  FOC_CHECK(stream.write(block) == 4000);
  const std::uint64_t reader = stream.attach_reader();
  std::vector<std::byte> out(8000);
  const auto take_all = [&] {
    while (stream.read(reader, out, 0ms).status == PcmStream::ReadStatus::Data) {
    }
  };
  take_all();
  std::this_thread::sleep_for(200ms);  // held
  take_all();
  const std::uint64_t at_start = stream.frames_read();
  FOC_CHECK(at_start >= 100 + 150);  // what it was sent while held
  stream.restart_clock();
  const auto started = Clock::now();
  std::this_thread::sleep_for(300ms);
  take_all();
  const auto played_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
  // The lead and what it has played since its start; the hold earns nothing more.
  FOC_CHECK(stream.frames_read() <= 100 + static_cast<std::uint64_t>(played_ms) + 1);
  FOC_CHECK(stream.frames_read() >= 100 + 250);
}

// The device plays the lesser of its sound and its picture (2026-12-20): at a start the
// picture is made behind the sound, and paced by the sound alone the sends stopped while the
// picture the device was to play ran out. The picture made and waiting behind the sound is let
// go (up to kMostPictureCredit) - never more sound for a picture not made yet.
FOC_TEST(stream_lets_its_waiting_picture_go) {
  using Clock = std::chrono::steady_clock;
  const PcmFormat format{.sample_rate = 1000, .channels = 1, .bits_per_sample = 16};
  // 10 pictures a second: picture n sits at n * 100 frames of the sound.
  const auto video = std::make_shared<foc::video::VideoFrames>(16, 16, 10, 100);
  PcmStream stream(format, {.capacity_frames = 8000, .lead_frames = 100}, video);
  const std::vector<float> block(8000, 0.0F);
  FOC_CHECK(stream.write(block) == 8000);
  const auto began = Clock::now();
  const std::uint64_t reader = stream.attach_reader();
  std::vector<std::byte> out(16000);
  const auto take_all = [&] {
    while (stream.read(reader, out, 0ms).status == PcmStream::ReadStatus::Data) {
    }
  };
  const auto paced = [&] {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count());
  };
  take_all();
  // Sent: sound to 100, picture to 20. None of the picture past that made yet: nothing more.
  stream.note_sent_ends(100, 20);
  take_all();
  const std::uint64_t unmade = stream.frames_read();
  FOC_CHECK(unmade <= 100 + paced() + 1);
  // Made through picture 1 (to 100 frames of the sound): those 80 go.
  video->decided(1);
  take_all();
  FOC_CHECK(stream.frames_read() >= unmade + 80);
  FOC_CHECK(stream.frames_read() <= 100 + 80 + paced() + 1);
  // Far behind and all made: no more than kMostPictureCredit of it.
  video->decided(1000);
  stream.note_sent_ends(7000, 0);
  take_all();
  const std::uint64_t most = std::uint64_t{format.sample_rate} * PcmStream::kMostPictureCredit.count();
  FOC_CHECK(stream.frames_read() <= 100 + most + paced() + 1);
  FOC_CHECK(stream.frames_read() >= most);
}

// Held at its start, a stream's sound went ahead in a rush and its picture was made behind it
// (2026-12-21): 5.9 s of sound to 3.2 s of picture as the device was told to play, and paced to
// the lead the sends then stopped while the picture ran down. Held, the sound goes no further
// than the picture made - or than real time, where that is more: it never waits on the
// picture. Told to play, the picture holds it back no more.
FOC_TEST(stream_held_keeps_its_sound_with_its_picture) {
  using Clock = std::chrono::steady_clock;
  const PcmFormat format{.sample_rate = 1000, .channels = 1, .bits_per_sample = 16};
  // 10 pictures a second: picture n sits at n * 100 frames of the sound.
  const auto video = std::make_shared<foc::video::VideoFrames>(16, 16, 10, 100);
  PcmStream stream(format, {.capacity_frames = 8000, .lead_frames = 5000}, video);
  stream.keep_with_picture();
  const std::vector<float> block(8000, 0.0F);
  FOC_CHECK(stream.write(block) == 8000);
  const auto began = Clock::now();
  const std::uint64_t reader = stream.attach_reader();
  std::vector<std::byte> out(16000);
  const auto take_all = [&] {
    while (stream.read(reader, out, 0ms).status == PcmStream::ReadStatus::Data) {
    }
  };
  const auto since = [](Clock::time_point from) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from).count());
  };
  // Nothing made: a fragment's sound, or real time where that is more - and no less.
  std::this_thread::sleep_for(150ms);
  take_all();
  FOC_CHECK(stream.frames_read() >= 1000);
  FOC_CHECK(stream.frames_read() <= std::max<std::uint64_t>(1000, since(began)) + 1);
  // Made through picture 10 (to 1000 frames of the sound): that far and a fragment, though its
  // lead is 5000.
  const std::uint64_t past = format.sample_rate * PcmStream::kKeptPast.count();
  video->decided(10);
  take_all();
  FOC_CHECK(stream.frames_read() >= 1000 + past);
  FOC_CHECK(stream.frames_read() <= std::max<std::uint64_t>(1000 + past, since(began)) + 1);
  std::this_thread::sleep_for(100ms);
  take_all();
  FOC_CHECK(stream.frames_read() <= std::max<std::uint64_t>(1000 + past, since(began)) + 1);
  // Told to play: its lead, picture or none.
  stream.restart_clock();
  const auto played = Clock::now();
  take_all();
  FOC_CHECK(stream.frames_read() >= 5000);
  FOC_CHECK(stream.frames_read() <= 5000 + since(played) + 1);
}

// While the device buffers, it is given what is ready (set_pacing(false)); with a picture, that is the
// sound with its picture. Let go, the sound went as far as the stream's buffer let it: with
// foobar2000's at 4 s, 8-12 s past the picture, and the device stopped when the picture ran out (mock
// TV, 2026-12-22). So it goes as far as when held: its picture made and a fragment, or real time.
FOC_TEST(stream_buffering_keeps_its_sound_with_its_picture) {
  using Clock = std::chrono::steady_clock;
  const PcmFormat format{.sample_rate = 1000, .channels = 1, .bits_per_sample = 16};
  // 10 pictures a second: picture n sits at n * 100 frames of the sound.
  const auto video = std::make_shared<foc::video::VideoFrames>(16, 16, 10, 100);
  PcmStream stream(format, {.capacity_frames = 8000, .lead_frames = 5000}, video);
  const std::vector<float> block(8000, 0.0F);
  FOC_CHECK(stream.write(block) == 8000);
  const auto began = Clock::now();
  const std::uint64_t reader = stream.attach_reader();
  FOC_CHECK(stream.set_pacing(false));
  std::vector<std::byte> out(16000);
  const auto take_all = [&](PcmStream& from, std::uint64_t token) {
    while (from.read(token, out, 0ms).status == PcmStream::ReadStatus::Data) {
    }
  };
  const auto since = [](Clock::time_point from) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from).count());
  };
  const std::uint64_t past = format.sample_rate * PcmStream::kKeptPast.count();
  // Nothing made: a fragment's sound, or real time where that is more.
  take_all(stream, reader);
  FOC_CHECK(stream.frames_read() >= past);
  FOC_CHECK(stream.frames_read() <= std::max<std::uint64_t>(past, since(began)) + 1);
  // Made through picture 10 (to 1000 frames of the sound): that far and a fragment, of all 8000.
  video->decided(10);
  take_all(stream, reader);
  FOC_CHECK(stream.frames_read() >= 1000 + past);
  FOC_CHECK(stream.frames_read() <= std::max<std::uint64_t>(1000 + past, since(began)) + 1);
  // Playing again: paced to its lead, picture or none.
  FOC_CHECK(stream.set_pacing(true));
  take_all(stream, reader);
  FOC_CHECK(stream.frames_read() >= 5000);
  // Without the bound, buffering takes all there is.
  const auto other_video = std::make_shared<foc::video::VideoFrames>(16, 16, 10, 100);
  PcmStream unbound(format, {.capacity_frames = 8000, .lead_frames = 5000, .picture_bounds_buffering = false},
                    other_video);
  FOC_CHECK(unbound.write(block) == 8000);
  const std::uint64_t unbound_reader = unbound.attach_reader();
  FOC_CHECK(unbound.set_pacing(false));
  take_all(unbound, unbound_reader);
  FOC_CHECK(unbound.frames_read() == 8000);
}

// A stream queued behind another is fetched ahead and played later (2026-12-20): paced from
// the fetch, each of one-stream-per-track was let hold more than the one before (3.5, 6.3,
// 9.2 s with a 3 s lead). Waiting to play, it may have its lead; paced from when it plays.
FOC_TEST(stream_queued_behind_another_is_paced_from_its_turn) {
  using Clock = std::chrono::steady_clock;
  const PcmFormat format{.sample_rate = 1000, .channels = 1, .bits_per_sample = 16};
  PcmStream stream(format, {.capacity_frames = 4000, .lead_frames = 100});
  stream.wait_to_play();
  const std::vector<float> block(4000, 0.0F);
  FOC_CHECK(stream.write(block) == 4000);
  const std::uint64_t reader = stream.attach_reader();
  std::vector<std::byte> out(8000);
  const auto take_all = [&] {
    while (stream.read(reader, out, 0ms).status == PcmStream::ReadStatus::Data) {
    }
  };
  take_all();
  std::this_thread::sleep_for(200ms);  // the stream before it still playing
  take_all();
  FOC_CHECK(stream.waiting_to_play());
  FOC_CHECK(stream.frames_read() <= 100 + 1);  // its lead, and no more
  stream.restart_clock();                      // its turn
  FOC_CHECK(!stream.waiting_to_play());
  const auto turn = Clock::now();
  std::this_thread::sleep_for(150ms);
  take_all();
  const auto played_ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - turn).count();
  FOC_CHECK(stream.frames_read() >= 100 + 100);
  FOC_CHECK(stream.frames_read() <= 100 + static_cast<std::uint64_t>(played_ms) + 1);
}

FOC_TEST(stream_round_trips_are_told_as_a_mean_and_a_spread) {
  PcmStream stream(kCd, {.capacity_frames = 8, .lead_frames = 0});
  FOC_CHECK(!stream.take_round_trips().has_value());  // none read: nothing to tell
  for (const std::uint32_t micros : {12'000U, 9'000U, 15'000U}) {
    stream.note_round_trip(micros);
  }
  const std::optional<PcmStream::RoundTrips> told = stream.take_round_trips();
  FOC_CHECK(told.has_value());
  FOC_CHECK(told.value_or(PcmStream::RoundTrips{}).mean_us == 12'000);
  FOC_CHECK(told.value_or(PcmStream::RoundTrips{}).spread_us == 3'000);  // half of 9 to 15 ms
  FOC_CHECK(!stream.take_round_trips().has_value());  // taken: the next second starts afresh
  stream.note_round_trip(700);
  FOC_CHECK(stream.take_round_trips().value_or(PcmStream::RoundTrips{}).spread_us == 0);
}

}  // namespace
