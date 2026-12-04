#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

#include "core/diagnostics/own_heap.h"
#include "core/video/host/audio_window.h"
#include "testing.h"

namespace {

using foc::video::AudioWindow;
using foc::video::SpectrumScratch;

// 100 frames a second of stereo in pages of 10 frames, at most 10 pages: one second.
constexpr AudioWindow::Limits kSecondInTenPages{.most_bytes = 800, .page_bytes = 80};

bool near(double value, double wanted, double tolerance) {
  return std::abs(value - wanted) <= tolerance;
}

// Whole numbers kept as samples come back exactly; this only says so without ==.
bool same(float value, float wanted) {
  return std::abs(value - wanted) < 1e-6F;
}

// Stereo frames numbered from `first`: the left sample is the frame's number, the
// right one its negative, so that any sample read back says where it came from.
std::vector<float> numbered(int first, int frames) {
  std::vector<float> out;
  for (int index = 0; index < frames; ++index) {
    out.push_back(static_cast<float>(first + index));
    out.push_back(static_cast<float>(-(first + index)));
  }
  return out;
}

// Sound is read back by its time in the stream; what was never appended, or has
// been forgotten, reads as silence.
FOC_TEST(audio_window_reads_back_by_time) {
  AudioWindow window(100, 2, kSecondInTenPages);
  FOC_CHECK(near(window.start(), 0.0, 1e-9) && near(window.end(), 0.0, 1e-9));
  window.append(numbered(0, 50));
  FOC_CHECK(near(window.start(), 0.0, 1e-9) && near(window.end(), 0.5, 1e-9));

  std::vector<float> out;
  window.read(0.10, 3, false, out);  // frames 10, 11, 12
  FOC_CHECK(out.size() == 6);
  FOC_CHECK(same(out.at(0), 10.0F) && same(out.at(1), -10.0F) && same(out.at(4), 12.0F) &&
            same(out.at(5), -12.0F));

  window.read(0.49, 3, false, out);  // frame 49, then two not yet appended
  FOC_CHECK(out.at(0) == 49.0F && out.at(2) == 0.0F && out.at(4) == 0.0F);
  window.read(-0.02, 3, false, out);  // two before the start, then frame 0
  FOC_CHECK(out.at(0) == 0.0F && out.at(2) == 0.0F && out.at(4) == 0.0F && out.at(5) == 0.0F);

  // The channels' average, as one channel.
  window.read(0.10, 2, true, out);
  FOC_CHECK(out.size() == 2 && out.at(0) == 0.0F && out.at(1) == 0.0F);  // n and -n cancel
}

// At the most it may hold (a second here), the oldest sound is written over though it
// is still wanted - and the window says how much, and up to when.
FOC_TEST(audio_window_forgets_what_is_old) {
  AudioWindow window(100, 2, kSecondInTenPages);
  window.append(numbered(0, 70));
  window.append(numbered(70, 80));  // 150 frames in all: the first 50 are forgotten
  FOC_CHECK(near(window.start(), 0.5, 1e-9) && near(window.end(), 1.5, 1e-9));
  FOC_CHECK(window.figures().lost == 50 && near(window.figures().lost_until, 0.5, 1e-9));
  FOC_CHECK(window.figures().pages == 10 && window.figures().grown == 10);
  std::vector<float> out;
  window.read(0.49, 2, false, out);  // frame 49 is gone, frame 50 is the oldest held
  FOC_CHECK(out.at(0) == 0.0F && out.at(2) == 50.0F);
  window.read(1.49, 1, false, out);
  FOC_CHECK(same(out.at(0), 149.0F) && same(out.at(1), -149.0F));

  // Starting again elsewhere in the stream.
  window.restart(10.0);
  FOC_CHECK(near(window.start(), 10.0, 1e-9) && near(window.end(), 10.0, 1e-9));
  window.append(numbered(7, 1));
  window.read(10.0, 1, false, out);
  FOC_CHECK(out.at(0) == 7.0F);
  window.read(1.0, 1, false, out);
  FOC_CHECK(out.at(0) == 0.0F);
}

// A full-scale sine shows as about 1 in its own bin and next to nothing far from it;
// each channel has its own spectrum.
FOC_TEST(audio_window_gives_a_spectrum) {
  constexpr std::uint32_t kRate = 48000;
  constexpr std::size_t kSize = 1024;
  constexpr double kLeftHz = 3000.0;   // bin 64 of 512
  constexpr double kRightHz = 6000.0;  // bin 128, at half the level
  AudioWindow window(kRate, 2, {});
  std::vector<float> sound;
  for (std::uint32_t frame = 0; frame < kRate / 2; ++frame) {
    const double time = static_cast<double>(frame) / kRate;
    sound.push_back(static_cast<float>(std::sin(2.0 * std::numbers::pi * kLeftHz * time)));
    sound.push_back(static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * kRightHz * time)));
  }
  window.append(sound);

  SpectrumScratch scratch;
  std::vector<float> out;
  window.spectrum(0.25, kSize, false, out, scratch);
  FOC_CHECK(out.size() == kSize);  // 512 bins for each of two channels
  const auto left = [&out](std::size_t bin) { return static_cast<double>(out.at(bin * 2)); };
  const auto right = [&out](std::size_t bin) { return static_cast<double>(out.at((bin * 2) + 1)); };
  FOC_CHECK(near(left(64), 1.0, 0.02) && left(128) < 0.01 && left(300) < 0.001);
  FOC_CHECK(near(right(128), 0.5, 0.01) && right(64) < 0.01);

  // As one channel: each tone at half its level.
  window.spectrum(0.25, kSize, true, out, scratch);
  FOC_CHECK(out.size() == kSize / 2);
  FOC_CHECK(near(static_cast<double>(out.at(64)), 0.5, 0.01) &&
            near(static_cast<double>(out.at(128)), 0.25, 0.01));

  // A size that is not a power of two is rounded down; silence gives nothing.
  window.spectrum(0.25, 1500, true, out, scratch);
  FOC_CHECK(out.size() == kSize / 2);
  window.spectrum(5.0, kSize, true, out, scratch);
  FOC_CHECK(out.at(64) == 0.0F);
}

// A visualizer asks for a spectrum every frame: with its scratch and its output kept,
// each one after the first allocates nothing (each used to cost four blocks, 53 KB).
// Reading samples back the same.
FOC_TEST(audio_window_reads_without_allocating_once_warm) {
  constexpr std::uint32_t kRate = 48000;
  AudioWindow window(kRate, 2, {});
  std::vector<float> sound(static_cast<std::size_t>(kRate), 0.25F);
  window.append(sound);
  SpectrumScratch scratch;
  std::vector<float> out;
  window.spectrum(0.5, 4096, false, out, scratch);  // warm: sized here
  window.read(0.5, 2048, false, out);
  const std::uint64_t before = foc::own_heap::figures().allocations;
  for (int frame = 0; frame < 120; ++frame) {
    const double time = 0.25 + (frame * 0.001);
    window.spectrum(time, 4096, frame % 2 == 0, out, scratch);
    window.spectrum(time, 1024, false, out, scratch);  // smaller: fits in what is there
    window.read(time, 2048, frame % 3 == 0, out);
  }
  FOC_CHECK_HEAP(foc::own_heap::figures().allocations - before == 0);
}

// Sound before what is wanted is let go - only that - and its pages hold the new.
FOC_TEST(audio_window_keeps_what_is_wanted) {
  AudioWindow window(100, 2, kSecondInTenPages);
  window.keep_from(0.3);
  window.append(numbered(0, 120));  // 1.2 s into a second's room: 0.3 s were not wanted
  FOC_CHECK(window.figures().lost == 0);
  FOC_CHECK(near(window.start(), 0.3, 1e-9) && near(window.end(), 1.2, 1e-9));
  std::vector<float> out;
  window.read(0.35, 1, false, out);
  FOC_CHECK(same(out.at(0), 35.0F));
  window.read(1.19, 1, false, out);
  FOC_CHECK(same(out.at(0), 119.0F));
  FOC_CHECK(window.figures().grown == 9);  // the three not wanted held the new at once
}

// Kept up with - what is wanted moving on with the sound - its pages go round: once a
// second is held (and the page being filled), nothing is allocated, at any rate up to
// 192 kHz.
FOC_TEST(audio_window_uses_its_pages_again) {
  for (const std::uint32_t rate : {44100U, 192000U}) {
    AudioWindow window(rate, 2, {});
    const std::vector<float> chunk(static_cast<std::size_t>(rate / 100) * 2, 0.5F);  // 10 ms
    double end = 0.0;
    std::uint64_t allocations = 0;
    for (int index = 0; index < 3000; ++index) {  // 30 s
      if (index == 300) {
        allocations = foc::own_heap::figures().allocations;
      }
      window.keep_from(end - 1.0);  // a second behind the newest is still read
      window.append(chunk);
      end = window.end();
    }
    FOC_CHECK_HEAP(foc::own_heap::figures().allocations == allocations);
    const AudioWindow::Figures figures = window.figures();
    const double second = static_cast<double>(rate) * 2 * sizeof(float);
    FOC_CHECK(figures.lost == 0);
    FOC_CHECK(static_cast<double>(figures.pages * figures.page_bytes) <
              second + (2.0 * static_cast<double>(figures.page_bytes)));
  }
}

// A start's rush - seconds of sound before the picture reads any - is all kept; once
// the picture keeps up again, the room beyond what it wanted goes after a calm.
FOC_TEST(audio_window_grows_for_a_rush_and_lets_go_after_a_calm) {
  constexpr std::uint32_t kRate = 48000;
  const auto start = AudioWindow::Clock::now();
  AudioWindow window(kRate, 2, {.calm = std::chrono::seconds(10)});
  const std::vector<float> chunk(static_cast<std::size_t>(kRate / 10) * 2, 0.5F);  // 100 ms
  window.keep_from(0.0);
  for (int index = 0; index < 60; ++index) {  // 6 s, none of it read yet
    window.append(chunk);
  }
  const std::size_t rushed = window.figures().pages;
  FOC_CHECK(window.figures().lost == 0 && rushed >= 35);  // 6 s of 48 kHz stereo: 2.3 MB
  for (int index = 0; index < 20; ++index) {              // then the picture keeps up
    window.keep_from(window.end() - 1.0);
    window.append(chunk);
    window.tend(start + std::chrono::milliseconds(100 * index));
  }
  FOC_CHECK(window.figures().pages == rushed && window.figures().let_go == 0);  // no calm yet
  window.keep_from(window.end() - 1.0);
  window.tend(start + std::chrono::seconds(11));
  window.append(chunk);
  window.tend(start + std::chrono::seconds(22));  // a calm through which ~1 s was wanted
  const AudioWindow::Figures after = window.figures();
  FOC_CHECK(after.let_go > 0 && after.pages <= 12);  // a second is ~6 pages: half again, and one
  std::vector<float> out;
  window.read(window.end() - 0.5, 4, false, out);  // what is wanted is still there
  FOC_CHECK(same(out.at(0), 0.5F));
}

// The worst the output takes, 24-bit 192 kHz stereo (1.54 MB a second as float): 10 s
// fit in the 16 MB it may hold; beyond, the oldest wanted sound is written over.
FOC_TEST(audio_window_holds_ten_seconds_of_hi_res_at_most) {
  constexpr std::uint32_t kRate = 192000;
  AudioWindow window(kRate, 2, {});
  FOC_CHECK(window.figures().limit_pages * window.figures().page_bytes <= std::size_t{16} << 20U);
  const std::vector<float> chunk(static_cast<std::size_t>(kRate) * 2, 0.25F);  // 1 s
  window.keep_from(0.0);
  for (int second = 0; second < 10; ++second) {
    window.append(chunk);
  }
  FOC_CHECK(window.figures().lost == 0 && near(window.start(), 0.0, 1e-9));
  window.append(chunk);
  window.append(chunk);  // 12 s wanted: more than there is room for
  FOC_CHECK(window.figures().lost > 0 && window.start() > 1.0);
  FOC_CHECK(window.figures().pages == window.figures().limit_pages);
}

}  // namespace
