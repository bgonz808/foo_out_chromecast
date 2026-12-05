// encoder_probe: which hardware encoders start in this process, on which card, and how long
// each try takes - built twice: as any program is, and marked for the discrete card (the
// export NVIDIA's and AMD's drivers read from a program's file, FOC_PREFER_DISCRETE). On a
// laptop with two cards NVIDIA's encoder is listed but refused to start in foobar2000
// (0x8000FFFF, ~400 ms, 2026-12-04): is it the card the process runs on?
//
//     encoder_probe [width height]
//     encoder_probe churn ROUNDS [VEN_xxxx] [alternate|finish|abrupt]
// churn: the vendor's encoder started, given a few pictures and let go - ROUNDS times, every
// other round finished first (drained), the rest let go at once - for teardown races in a
// vendor's encoder (NVIDIA's crashed foobar2000 after a picture ended, 2026-12-05). Exit 0
// if every round came back; a crash ends the process (no crash dialog: see main).
#include <Windows.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <span>
#include <string>
#include <vector>
#include <string_view>

#include "core/video/codec.h"
#include "core/video/encode/nv12.h"
#include "core/video/encode/video_encoder.h"

#ifdef FOC_PREFER_DISCRETE
// NOLINTBEGIN: names and linkage the drivers look for
extern "C" {
extern __declspec(dllexport) DWORD NvOptimusEnablement;
extern __declspec(dllexport) int AmdPowerXpressRequestHighPerformance;
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
// NOLINTEND
#endif

namespace {

using foc::video::Codec;
using foc::video::VideoEncoder;

constexpr std::uint32_t kFramesPerSecond = 60;
constexpr std::uint32_t kKbps = 8000;

void try_vendor(Codec codec, std::string_view vendor, std::uint32_t width, std::uint32_t height) {
  VideoEncoder encoder;
  VideoEncoder::Setup setup;
  setup.width = width;
  setup.height = height;
  setup.frames_per_second = kFramesPerSecond;
  setup.codec = codec;
  setup.on_gpu = true;
  setup.prefer_vendor = std::string(vendor);
  setup.settings.kbps = kKbps;
  setup.settings.keyframe_seconds = 2;
  const auto started = std::chrono::steady_clock::now();
  const bool ok = encoder.start(setup);
  const auto took =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
  std::cout << (codec == Codec::H264 ? "H.264" : "HEVC ") << "  prefer " << vendor << ": ";
  if (ok) {
    std::cout << encoder.name() << (encoder.hardware() ? " (hardware" : " (software")
              << (encoder.gpu() ? ", textures)" : ", memory)") << " in " << took << " ms\n";
  } else {
    std::cout << "none started in " << took << " ms: " << encoder.problem() << '\n';
  }
  for (const std::string& other : encoder.passed_over()) {
    std::cout << "        passed over: " << other << '\n';
  }
}

// The churn (see the top). Says every 25 rounds how far it got.
int churn(std::uint32_t rounds, std::string_view vendor, std::string_view mode) {
  constexpr std::uint32_t kWidth = 1920;
  constexpr std::uint32_t kHeight = 1080;
  constexpr std::uint32_t kPictures = 8;
  constexpr std::uint32_t kTellEvery = 25;
  constexpr std::byte kGrey{0x80};
  std::vector<std::byte> picture(foc::video::nv12_bytes(kWidth, kHeight), kGrey);
  std::vector<foc::video::EncodedFrame> frames;
  std::string name;
  for (std::uint32_t round = 0; round < rounds; ++round) {
    VideoEncoder encoder;
    VideoEncoder::Setup setup;
    setup.width = kWidth;
    setup.height = kHeight;
    setup.frames_per_second = kFramesPerSecond;
    setup.on_gpu = true;
    setup.prefer_vendor = std::string(vendor);
    setup.settings.kbps = kKbps;
    setup.settings.keyframe_seconds = 2;
    setup.settings.low_latency = true;
    if (!encoder.start(setup)) {
      std::cout << "round " << round << ": no encoder (" << encoder.problem() << ")\n";
      return 1;
    }
    name = encoder.name();
    frames.clear();
    for (std::uint32_t number = 0; number < kPictures; ++number) {
      if (!encoder.encode(picture, number == 0, frames)) {
        std::cout << "round " << round << ": " << encoder.problem() << '\n';
        break;
      }
    }
    if (mode == "finish" || (mode != "abrupt" && round % 2 == 0)) {
      encoder.finish(frames);
    }
    if ((round + 1) % kTellEvery == 0) {
      std::cout << "  " << (round + 1) << " rounds (" << name << ")\n" << std::flush;
    }
  }
  std::cout << "churn done: " << rounds << " rounds of " << name << '\n';
  return 0;
}

int run(std::span<char* const> arguments) {
  if (arguments.size() >= 3 && std::string_view(arguments.subspan(1).front()) == "churn") {
    constexpr int kBase = 10;
    const auto rounds = static_cast<std::uint32_t>(std::strtoul(arguments.subspan(2).front(), nullptr, kBase));
    if (arguments.size() >= 6) {  // the encoders' rest, in ms (see video_encoder.h)
      foc::video::set_encoder_rest(
          std::chrono::milliseconds(std::strtoul(arguments.subspan(5).front(), nullptr, kBase)));
    }
    return churn(rounds, arguments.size() >= 4 ? std::string_view(arguments.subspan(3).front()) : "VEN_10DE",
                 arguments.size() >= 5 ? std::string_view(arguments.subspan(4).front()) : "alternate");
  }
  constexpr std::uint32_t kWidth = 1920;
  constexpr std::uint32_t kHeight = 1080;
  std::uint32_t width = kWidth;
  std::uint32_t height = kHeight;
  if (arguments.size() == 3) {
    constexpr int kBase = 10;
    width = static_cast<std::uint32_t>(std::strtoul(arguments.subspan(1).front(), nullptr, kBase));
    height = static_cast<std::uint32_t>(std::strtoul(arguments.subspan(2).front(), nullptr, kBase));
  }
#ifdef FOC_PREFER_DISCRETE
  std::cout << "marked for the discrete card\n";
#else
  std::cout << "not marked\n";
#endif
  for (const Codec codec : {Codec::H264, Codec::Hevc}) {
    for (const std::string_view vendor : {"VEN_8086", "VEN_10DE", "VEN_10DE"}) {
      try_vendor(codec, vendor, width, height);
    }
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  // A crash ends the process quietly: no dialog on the screen (a churn looks for crashes).
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  try {
    return run(std::span<char* const>(argv, static_cast<std::size_t>(argc)));
  } catch (const std::exception& failure) {
    // C stdio here: iostream output can itself throw, and nothing may escape main().
    (void)std::fputs(failure.what(), stderr);
    (void)std::fputs("\n", stderr);
  } catch (...) {
    (void)std::fputs("failed\n", stderr);
  }
  return 1;
}
