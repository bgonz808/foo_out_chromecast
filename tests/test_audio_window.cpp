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
  AudioWindow window(100, 2, 1.0);  // 100 frames a second, one second kept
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

// Only the latest second is kept; older sound is gone and the window says so.
FOC_TEST(audio_window_forgets_what_is_old) {
  AudioWindow window(100, 2, 1.0);
  window.append(numbered(0, 70));
  window.append(numbered(70, 80));  // 150 frames in all: the first 50 are forgotten
  FOC_CHECK(near(window.start(), 0.5, 1e-9) && near(window.end(), 1.5, 1e-9));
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
  AudioWindow window(kRate, 2, 1.0);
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
  AudioWindow window(kRate, 2, 1.0);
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
  FOC_CHECK(foc::own_heap::figures().allocations - before == 0);
}

}  // namespace
