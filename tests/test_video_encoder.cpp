#include <Windows.h>

#include <Psapi.h>
#include <timeapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/video/encode/encoder_catalog.h"
#include "core/video/encode/frame_kind.h"
#include "core/video/encode/nv12.h"
#include "core/video/encode/video_encoder.h"
#include "testing.h"

namespace {

using foc::video::bgra_to_nv12;
using foc::video::bgra_to_nv12_plain;
using foc::video::bgra_to_nv12_with;
using foc::video::EncodedFrame;
using foc::video::nv12_bytes;
using foc::video::Nv12Path;
using foc::video::VideoEncoder;

std::uint32_t colour(std::uint32_t red, std::uint32_t green, std::uint32_t blue) {
  return (red << 16U) | (green << 8U) | blue;
}

// Known colours come out as the television standard's numbers: white and black at the
// ends of the limited range with no colour, primaries where the standard puts them.
FOC_TEST(nv12_follows_the_hd_standard) {
  const auto convert = [](std::uint32_t pixel) {
    const std::vector<std::uint32_t> picture(4, pixel);  // 2x2 of one colour
    std::vector<std::byte> out(nv12_bytes(2, 2));
    bgra_to_nv12(picture, 2, 2, out);
    return out;
  };
  const auto is = [](const std::vector<std::byte>& got, int brightness, int blue_side, int red_side) {
    return got.size() == 6 && std::to_integer<int>(got.at(0)) == brightness &&
           std::to_integer<int>(got.at(3)) == brightness && std::to_integer<int>(got.at(4)) == blue_side &&
           std::to_integer<int>(got.at(5)) == red_side;
  };
  FOC_CHECK(is(convert(colour(255, 255, 255)), 235, 128, 128));
  FOC_CHECK(is(convert(colour(0, 0, 0)), 16, 128, 128));
  FOC_CHECK(is(convert(colour(255, 0, 0)), 63, 102, 240));
  FOC_CHECK(is(convert(colour(0, 255, 0)), 173, 42, 26));
  FOC_CHECK(is(convert(colour(0, 0, 255)), 32, 240, 118));

  // A 2x2 block shares one colour: that of its pixels' average. Brightness stays per pixel.
  const std::vector<std::uint32_t> mixed{colour(255, 255, 255), colour(0, 0, 0), colour(0, 0, 0),
                                         colour(255, 255, 255)};
  std::vector<std::byte> out(nv12_bytes(2, 2));
  bgra_to_nv12(mixed, 2, 2, out);
  FOC_CHECK(std::to_integer<int>(out.at(0)) == 235 && std::to_integer<int>(out.at(1)) == 16);
  FOC_CHECK(std::to_integer<int>(out.at(4)) == 128 && std::to_integer<int>(out.at(5)) == 128);

  // Sizes that do not fit are left alone.
  std::vector<std::byte> small(3, std::byte{7});
  bgra_to_nv12(mixed, 2, 2, small);
  FOC_CHECK(small.at(0) == std::byte{7});
}

// Pictures go in and the same number of frames comes out, in order, the first a
// keyframe that our own reader recognises, and a later one a keyframe on request.
// Uses whatever encoder this PC has; without any, there is nothing to check.
// The fast conversion gives exactly the plain one's bytes: every width from 2 to 66
// (both sides of the 16-pixel steps), and a whole 1080p picture of noise.
FOC_TEST(nv12_fast_matches_plain) {
  std::uint32_t seed = 12345;
  const auto noise = [&seed] {
    seed = (seed * 1664525U) + 1013904223U;
    return seed;
  };
  bool same = true;
  for (std::uint32_t width = 2; width <= 66; width += 2) {
    std::vector<std::uint32_t> picture(static_cast<std::size_t>(width) * 4);
    for (std::uint32_t& pixel : picture) {
      pixel = noise();
    }
    std::vector<std::byte> plain(nv12_bytes(width, 4));
    bgra_to_nv12_plain(picture, width, 4, plain);
    for (const Nv12Path path : {Nv12Path::Sse41, Nv12Path::Avx2}) {
      std::vector<std::byte> fast(nv12_bytes(width, 4));
      bgra_to_nv12_with(path, picture, width, 4, fast);
      same = same && fast == plain;
    }
  }
  FOC_CHECK(same);
  constexpr std::uint32_t kWidth = 1920;
  constexpr std::uint32_t kHeight = 1080;
  std::vector<std::uint32_t> picture(static_cast<std::size_t>(kWidth) * kHeight);
  for (std::uint32_t& pixel : picture) {
    pixel = noise();
  }
  std::vector<std::byte> fast(nv12_bytes(kWidth, kHeight));
  std::vector<std::byte> plain(nv12_bytes(kWidth, kHeight));
  const auto timed = [&](auto&& run) {
    constexpr int kRounds = 20;
    const auto started = std::chrono::steady_clock::now();
    for (int round = 0; round < kRounds; ++round) {
      run();
    }
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() /
           kRounds;
  };
  const double plain_ms = timed([&] { bgra_to_nv12_plain(picture, kWidth, kHeight, plain); });
  std::vector<std::byte> middle(nv12_bytes(kWidth, kHeight));
  const double sse41_ms =
      timed([&] { bgra_to_nv12_with(Nv12Path::Sse41, picture, kWidth, kHeight, middle); });
  const double fast_ms = timed([&] { bgra_to_nv12(picture, kWidth, kHeight, fast); });
  FOC_CHECK(fast == plain && middle == plain);
  std::cout << "  1080p to NV12: best " << fast_ms << " ms, SSE4.1 " << sse41_ms << " ms, plain " << plain_ms
            << " ms\n";
}

// With Direct3D input (the hardware encoder on its own graphics device), pictures from
// memory still become frames: uploaded into textures first.
FOC_TEST(h264_encoder_takes_pictures_as_textures) {
  constexpr std::uint32_t kWidth = 1280;
  constexpr std::uint32_t kHeight = 720;
  VideoEncoder encoder;
  VideoEncoder::Setup setup;
  setup.width = kWidth;
  setup.height = kHeight;
  setup.frames_per_second = 30;
  setup.settings.kbps = 2000;
  setup.settings.effort = 50;  // as the picture pipeline sets it
  setup.settings.keyframe_seconds = 2;
  setup.settings.low_latency = true;
  setup.on_gpu = true;
  if (!encoder.start(setup) || !encoder.hardware()) {
    std::cout << "  (no hardware encoder here: skipped)\n";
    return;
  }
  std::cout << "  " << encoder.name() << (encoder.gpu() ? ": textures" : ": memory") << " - "
            << encoder.gpu_note() << '\n';
  std::vector<std::byte> nv12(nv12_bytes(kWidth, kHeight), std::byte{128});
  std::vector<EncodedFrame> out;
  bool encoded = true;
  int frame = 0;
  for (; frame < 30 && encoded; ++frame) {
    encoded = encoder.encode(nv12, frame == 0, out);
  }
  if (!encoded) {
    std::cout << "  failed at picture " << (frame - 1) << ": " << encoder.problem() << '\n';
  }
  FOC_CHECK(encoded);
  encoder.finish(out);
  FOC_CHECK(out.size() >= 25 && !out.empty() && out.front().key);
}

// Memory input against texture input at the cast size: CPU time per picture handed
// over (measured, printed; both must turn every picture into a frame).
FOC_TEST(h264_encoder_memory_and_textures_measured) {
  constexpr std::uint32_t kWidth = 1920;
  constexpr std::uint32_t kHeight = 1080;
  constexpr int kPictures = 120;
  std::vector<std::byte> nv12(nv12_bytes(kWidth, kHeight), std::byte{128});
  // As while hosting a visualizer (FullSpeed): full speed and 1 ms timers, which the
  // encoder's events wait on (Windows ignores the request from a windowless process
  // unless it opts out of throttling).
  PROCESS_POWER_THROTTLING_STATE full{.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION,
                                      .ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED |
                                                     PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION,
                                      .StateMask = 0};
  SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &full, sizeof(full));
  timeBeginPeriod(1);
  const auto cpu_ms = [] {
    FILETIME created{};
    FILETIME ended{};
    FILETIME kernel{};
    FILETIME user{};
    GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user);
    const auto value = [](const FILETIME& time) {
      return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32U) | time.dwLowDateTime;
    };
    constexpr double kTicksPerMs = 10000.0;
    return static_cast<double>(value(kernel) + value(user)) / kTicksPerMs;
  };
  for (const bool textures : {false, true}) {
    VideoEncoder encoder;
    VideoEncoder::Setup setup;
    setup.width = kWidth;
    setup.height = kHeight;
    setup.frames_per_second = 60;
    setup.settings.kbps = 8000;
    setup.settings.effort = 50;
    setup.settings.keyframe_seconds = 2;
    setup.settings.low_latency = true;
    setup.on_gpu = textures;
    if (!encoder.start(setup) || !encoder.hardware()) {
      std::cout << "  (no hardware encoder here: skipped)\n";
      return;
    }
    std::vector<EncodedFrame> out;
    const auto started = std::chrono::steady_clock::now();
    const double cpu_started = cpu_ms();
    for (int picture = 0; picture < kPictures; ++picture) {
      // A moving band, so that every picture differs.
      const std::size_t row = static_cast<std::size_t>(picture) * 8 % kHeight;
      std::fill_n(nv12.begin() + static_cast<std::ptrdiff_t>(row * kWidth), kWidth,
                  std::byte{static_cast<unsigned char>(picture)});
      FOC_CHECK(encoder.encode(nv12, picture == 0, out));
      encoder.collect(out);
    }
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    const double cpu = cpu_ms() - cpu_started;
    const bool took_textures = encoder.gpu();  // finish() closes the encoder
    FOC_CHECK(took_textures == textures);
    encoder.finish(out);
    FOC_CHECK(out.size() == static_cast<std::size_t>(kPictures));
    std::cout << "  1080p60 " << (took_textures ? "textures" : "memory") << ": " << (ms / kPictures)
              << " ms a picture (wall), " << (cpu / kPictures) << " ms CPU, " << out.size() << " frames\n";
  }
  timeEndPeriod(1);
}

FOC_TEST(h264_encoder_turns_pictures_into_frames) {
  constexpr std::uint32_t kWidth = 320;
  constexpr std::uint32_t kHeight = 240;
  constexpr std::uint32_t kPictures = 45;
  constexpr std::uint32_t kForcedKey = 30;
  VideoEncoder encoder;
  VideoEncoder::Setup setup;
  setup.width = kWidth;
  setup.height = kHeight;
  setup.frames_per_second = 30;
  setup.settings.kbps = 800;
  setup.settings.effort = 50;
  setup.settings.keyframe_seconds = 10;
  if (!encoder.start(setup)) {
    std::cout << "    (no H.264 encoder here: " << encoder.problem() << ")\n";
    return;
  }
  std::cout << "    encoder: " << encoder.name() << (encoder.hardware() ? " (hardware)" : " (software)")
            << '\n';

  std::vector<std::uint32_t> picture(static_cast<std::size_t>(kWidth) * kHeight);
  std::vector<std::byte> nv12(nv12_bytes(kWidth, kHeight));
  std::vector<EncodedFrame> frames;
  for (std::uint32_t number = 0; number < kPictures; ++number) {
    // A bar that moves across a gradient: something for the encoder to predict.
    for (std::uint32_t row = 0; row < kHeight; ++row) {
      for (std::uint32_t column = 0; column < kWidth; ++column) {
        const bool bar = (column + (kWidth - (number * 4))) % kWidth < 24;
        picture.at((static_cast<std::size_t>(row) * kWidth) + column) =
            bar ? colour(255, 220, 40) : colour(column % 256, row % 256, 90);
      }
    }
    bgra_to_nv12(picture, kWidth, kHeight, nv12);
    FOC_CHECK(encoder.encode(nv12, number == kForcedKey, frames));
  }
  encoder.finish(frames);

  FOC_CHECK(frames.size() == kPictures);
  bool in_order = true;
  for (std::size_t index = 0; index < frames.size(); ++index) {
    in_order = in_order && frames.at(index).number == index && !frames.at(index).bytes.empty();
  }
  FOC_CHECK(in_order);
  if (frames.size() == kPictures) {
    FOC_CHECK(frames.front().key);
    FOC_CHECK(foc::video::classify_frame(foc::video::Codec::H264, frames.front().bytes.view()) ==
              foc::video::FrameKind::Key);
    FOC_CHECK(frames.at(kForcedKey).key);
    FOC_CHECK(!frames.at(kForcedKey - 1).key);
  }
}

// Pictures from memory go to the encoder in buffers from a pool, not in one made for each
// (at 1080p60 that was 3.1 MB 60 times a second: 52,700 page faults a second, 2026-12-04).
// A steady encode - the software encoder, and the hardware one given memory - never runs
// the pool dry.
FOC_TEST(h264_encoder_reuses_its_picture_buffers) {
  constexpr std::uint32_t kWidth = 320;
  constexpr std::uint32_t kHeight = 240;
  constexpr std::uint32_t kPictures = 120;
  for (const bool hardware : {false, true}) {
    VideoEncoder encoder;
    VideoEncoder::Setup setup;
    setup.width = kWidth;
    setup.height = kHeight;
    setup.frames_per_second = 60;
    setup.settings.kbps = 800;
    setup.settings.keyframe_seconds = 10;
    setup.settings.low_latency = true;
    setup.allow_hardware = hardware;
    if (!encoder.start(setup) || encoder.hardware() != hardware) {
      std::cout << "    (no " << (hardware ? "hardware" : "software") << " H.264 encoder here)\n";
      continue;
    }
    std::vector<std::uint32_t> picture(static_cast<std::size_t>(kWidth) * kHeight);
    std::vector<std::byte> nv12(nv12_bytes(kWidth, kHeight));
    std::vector<EncodedFrame> frames;
    bool encoded = true;
    for (std::uint32_t number = 0; number < kPictures; ++number) {
      std::ranges::fill(picture, colour(number % 256, 90, 200));
      bgra_to_nv12(picture, kWidth, kHeight, nv12);
      encoded = encoded && encoder.encode(nv12, false, frames);
    }
    encoder.finish(frames);
    std::cout << "    " << encoder.name() << ": " << encoder.unpooled() << " of " << kPictures
              << " pictures in a buffer of their own\n";
    FOC_CHECK(encoded);
    FOC_CHECK(frames.size() == kPictures);
    FOC_CHECK(encoder.unpooled() == 0);
  }
}

// Started and stopped many times in a row - let go at once, or finished first - the
// encoder never takes the process down: a shut-down encoder rests before its last release
// (NVIDIA's left work queued that ran into freed memory; released in the wrong order,
// Intel's library was unloaded under its encoder - both found by tools/encoder_probe churn,
// 2026-12-05). Whatever encoder this PC has.
FOC_TEST(h264_encoder_started_and_stopped_many_times) {
  constexpr std::uint32_t kWidth = 640;
  constexpr std::uint32_t kHeight = 360;
  constexpr int kRounds = 12;
  constexpr int kPictures = 4;
  std::vector<std::byte> nv12(nv12_bytes(kWidth, kHeight), std::byte{0x80});
  std::vector<EncodedFrame> frames;
  int started = 0;
  for (int round = 0; round < kRounds; ++round) {
    VideoEncoder encoder;
    VideoEncoder::Setup setup;
    setup.width = kWidth;
    setup.height = kHeight;
    setup.frames_per_second = 60;
    setup.settings.kbps = 2000;
    setup.settings.low_latency = true;
    setup.on_gpu = true;
    if (!encoder.start(setup)) {
      continue;
    }
    ++started;
    frames.clear();
    for (int picture = 0; picture < kPictures; ++picture) {
      (void)encoder.encode(nv12, picture == 0, frames);
    }
    if (round % 3 == 0) {
      encoder.finish(frames);
    }
  }
  foc::video::let_resting_encoders_go();
  std::cout << "    " << started << " of " << kRounds << " started and stopped\n";
  FOC_CHECK(started == kRounds || started == 0);
}

// This process's private memory, in MB.
double private_megabytes() {
  constexpr double kMegabyte = 1024.0 * 1024.0;
  PROCESS_MEMORY_COUNTERS_EX counters{};
  counters.cb = sizeof(counters);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the API takes the base struct
  (void)GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                             sizeof(counters));
  return static_cast<double>(counters.PrivateUsage) / kMegabyte;
}

// Windows' software encoder is let go at once, unlike a hardware one: started again and again
// (settings tried one after another) it holds what one holds. Resting, 16 held 5.3 GB.
FOC_TEST(h264_software_encoders_do_not_pile_up) {
  constexpr std::uint32_t kWidth = 1280;
  constexpr std::uint32_t kHeight = 720;
  constexpr int kRounds = 8;
  constexpr double kMostOfOne = 2.0;
  const std::vector<std::byte> nv12(nv12_bytes(kWidth, kHeight), std::byte{0x80});
  std::vector<EncodedFrame> frames;
  const double before = private_megabytes();
  double one = 0.0;
  double most = 0.0;
  for (int round = 0; round < kRounds; ++round) {
    VideoEncoder encoder;
    VideoEncoder::Setup setup;
    setup.width = kWidth;
    setup.height = kHeight;
    setup.frames_per_second = 60;
    setup.settings.kbps = 8000;
    setup.allow_hardware = false;
    if (!encoder.start(setup)) {
      std::cout << "    (no software H.264 encoder here: " << encoder.problem() << ")\n";
      return;
    }
    FOC_CHECK(encoder.encode(nv12, true, frames));
    const double held = private_megabytes() - before;
    one = round == 0 ? held : one;
    most = std::max(most, held);
  }
  std::cout << "    one holds " << one << " MB, " << kRounds << " in a row at most " << most << " MB\n";
  FOC_CHECK(most < one * kMostOfOne);
}

// An encoder that refused to be created is not tried again in this process (on the user's
// laptop NVIDIA's refuses in a process Windows runs on the Intel card: ~190 ms a try).
// Elsewhere there is nothing to see: said, and passed.
FOC_TEST(h264_encoder_refused_is_not_tried_again) {
  const auto start_preferring = [](std::string_view vendor, std::vector<std::string>& passed) {
    VideoEncoder encoder;
    VideoEncoder::Setup setup;
    setup.width = 320;
    setup.height = 240;
    setup.frames_per_second = 30;
    setup.settings.kbps = 800;
    setup.on_gpu = true;
    setup.prefer_vendor = std::string(vendor);
    (void)encoder.start(setup);
    passed.assign(encoder.passed_over().begin(), encoder.passed_over().end());
  };
  const auto any = [](const std::vector<std::string>& lines, std::string_view words) {
    return std::ranges::any_of(
        lines, [words](const std::string& line) { return line.find(words) != std::string::npos; });
  };
  for (const std::string_view vendor : {"VEN_10DE", "VEN_1002", "VEN_8086"}) {
    std::vector<std::string> first;
    start_preferring(vendor, first);
    if (!any(first, "could not be created")) {
      continue;
    }
    std::vector<std::string> second;
    start_preferring(vendor, second);
    std::cout << "    " << vendor << ": refused, then " << (second.empty() ? "-" : second.front()) << '\n';
    FOC_CHECK(any(second, "not tried again"));
    FOC_CHECK(!any(second, "could not be created"));
    return;
  }
  std::cout << "    (no hardware encoder refuses here)\n";
}

// A still picture costs next to nothing: the frames after the first show nothing new.
// (Measured, not just asserted: prints the bytes and the kinds of unit per frame.)
FOC_TEST(h264_encoder_still_picture_is_cheap) {
  constexpr std::uint32_t kWidth = 1920;
  constexpr std::uint32_t kHeight = 1080;
  constexpr std::uint32_t kPictures = 120;
  VideoEncoder encoder;
  VideoEncoder::Setup setup;
  setup.width = kWidth;
  setup.height = kHeight;
  setup.frames_per_second = 60;
  setup.settings.kbps = 8000;
  setup.settings.effort = 50;
  setup.settings.keyframe_seconds = 2;
  if (!encoder.start(setup)) {
    std::cout << "    (no H.264 encoder here: " << encoder.problem() << ")\n";
    return;
  }
  std::vector<std::uint32_t> picture(static_cast<std::size_t>(kWidth) * kHeight);
  for (std::size_t index = 0; index < picture.size(); ++index) {
    picture.at(index) =
        colour(static_cast<std::uint32_t>(index % 251), static_cast<std::uint32_t>(index % 241), 90);
  }
  std::vector<std::byte> nv12(nv12_bytes(kWidth, kHeight));
  bgra_to_nv12(picture, kWidth, kHeight, nv12);
  std::vector<EncodedFrame> frames;
  for (std::uint32_t number = 0; number < kPictures; ++number) {
    FOC_CHECK(encoder.encode(nv12, false, frames));
  }
  encoder.finish(frames);
  std::size_t later_bytes = 0;
  std::array<std::size_t, 32> unit_bytes{};
  for (std::size_t index = 1; index < frames.size(); ++index) {
    const std::span<const std::byte> bytes = frames.at(index).bytes.view();
    later_bytes += bytes.size();
    // Units: after each start code 00 00 01, the type is the low five bits.
    std::size_t start = 0;
    std::size_t type = 0;
    for (std::size_t at = 0; at + 3 < bytes.size(); ++at) {
      if (bytes[at] == std::byte{0} && bytes[at + 1] == std::byte{0} && bytes[at + 2] == std::byte{1}) {
        if (start != 0) {
          unit_bytes.at(type) += at - start;
        }
        type = std::to_integer<std::size_t>(bytes[at + 3]) & 0x1FU;
        start = at + 3;
      }
    }
    if (start != 0) {
      unit_bytes.at(type) += bytes.size() - start;
    }
  }
  const std::size_t average = frames.size() > 1 ? later_bytes / (frames.size() - 1) : 0;
  std::cout << "    still picture: first frame " << frames.front().bytes.size() << " bytes, then " << average
            << " bytes a frame on average; by unit type:";
  for (std::size_t type = 0; type < unit_bytes.size(); ++type) {
    if (unit_bytes.at(type) != 0) {
      std::cout << ' ' << type << '=' << unit_bytes.at(type);
    }
  }
  std::cout << '\n';
}

}  // namespace
