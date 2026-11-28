// foc_flac - encodes a PCM WAV file with the project's FLAC encoder.
//
//   foc_flac <input.wav> <output.flac>
//   foc_flac bench <input.wav>              times the encoder alone
//
// For verification, not for use: the output is decoded with the reference decoder
// and compared with the input, sample for sample. Reads 16- and 24-bit PCM, mono
// or stereo.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/flac/encoder.h"

namespace {

constexpr unsigned kBitsPerByte = 8;

std::uint32_t little_endian(std::span<const char> bytes) {
  std::uint32_t value = 0;
  for (std::size_t index = bytes.size(); index-- > 0;) {
    value = (value << kBitsPerByte) | static_cast<unsigned char>(bytes[index]);
  }
  return value;
}

struct Wave {
  foc::FlacEncoder::Format format;
  std::span<const char> data;
};

// Finds the "fmt " and "data" chunks of a RIFF/WAVE file.
Wave parse_wave(std::span<const char> file) {
  constexpr std::size_t kRiffHeader = 12;
  constexpr std::size_t kChunkHeader = 8;
  constexpr std::size_t kFormatFields = 16;
  constexpr std::size_t kBitsField = 14;
  constexpr std::uint32_t kPcm = 1;
  constexpr std::uint32_t kExtensible = 0xFFFE;
  if (file.size() < kRiffHeader || std::string_view(file.data(), 4) != "RIFF" ||
      std::string_view(file.subspan(8).data(), 4) != "WAVE") {
    throw std::runtime_error("not a RIFF/WAVE file");
  }
  Wave wave;
  bool have_format = false;
  std::size_t position = kRiffHeader;
  while (position + kChunkHeader <= file.size()) {
    const std::string_view tag(file.subspan(position).data(), 4);
    const std::size_t declared = little_endian(file.subspan(position + 4, 4));
    const std::size_t available = file.size() - position - kChunkHeader;
    const std::span<const char> body = file.subspan(position + kChunkHeader, std::min(declared, available));
    if (tag == "fmt " && body.size() >= kFormatFields) {
      const std::uint32_t tag_value = little_endian(body.subspan(0, 2));
      if (tag_value != kPcm && tag_value != kExtensible) {
        throw std::runtime_error("not PCM");
      }
      wave.format.channels = static_cast<std::uint16_t>(little_endian(body.subspan(2, 2)));
      wave.format.sample_rate = little_endian(body.subspan(4, 4));
      wave.format.bits_per_sample = static_cast<std::uint16_t>(little_endian(body.subspan(kBitsField, 2)));
      have_format = true;
    } else if (tag == "data") {
      wave.data = body;
      break;
    }
    position += kChunkHeader + declared + (declared % 2);
  }
  if (!have_format || wave.data.empty()) {
    throw std::runtime_error("no format or no audio data");
  }
  return wave;
}

int run(std::span<const std::string_view> arguments) {
  constexpr unsigned kSixteen = 16;
  constexpr unsigned kTwentyFour = 24;
  // An optional last argument pins the instruction set, to test each build of the
  // arithmetic loops.
  if (!arguments.empty()) {
    using Set = foc::FlacEncoder::InstructionSet;
    constexpr std::array<std::pair<std::string_view, Set>, 3> kSets{
        {{"baseline", Set::Baseline}, {"sse41", Set::Sse41}, {"avx2", Set::Avx2}}};
    const auto pinned = std::ranges::find(kSets, arguments.back(), &std::pair<std::string_view, Set>::first);
    if (pinned != kSets.end()) {
      foc::FlacEncoder::set_instruction_set(pinned->second);
      arguments = arguments.first(arguments.size() - 1);
    }
  }
  const bool benchmark = arguments.size() == 2 && arguments[0] == "bench";
  if (arguments.size() != 2) {
    (void)std::fputs("usage: foc_flac <input.wav> <output.flac>\n       foc_flac bench <input.wav>\n",
                     stderr);
    return 2;
  }
  std::ifstream in(std::filesystem::path(arguments[benchmark ? 1 : 0]), std::ios::binary);
  const std::vector<char> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const Wave wave = parse_wave(file);
  const unsigned bits = wave.format.bits_per_sample;
  if ((bits != kSixteen && bits != kTwentyFour) || wave.format.channels < 1 || wave.format.channels > 2) {
    throw std::runtime_error("only 16- or 24-bit, mono or stereo");
  }

  const std::size_t width = bits / kBitsPerByte;
  std::vector<std::int32_t> samples;
  samples.reserve(wave.data.size() / width);
  for (std::size_t position = 0; position + width <= wave.data.size(); position += width) {
    // Two's complement of `bits` bits: the upper half of the range is negative.
    const std::uint32_t raw = little_endian(wave.data.subspan(position, width));
    const std::uint32_t sign_bit = std::uint32_t{1} << (bits - 1);
    const std::int64_t value =
        raw >= sign_bit ? std::int64_t{raw} - (std::int64_t{sign_bit} * 2) : std::int64_t{raw};
    samples.push_back(static_cast<std::int32_t>(value));
  }

  const auto encode = [&wave, &samples] {
    foc::FlacEncoder encoder(wave.format);
    std::vector<std::byte> stream = encoder.stream_header();
    encoder.write(samples, stream);
    encoder.finish(stream);
    return stream;
  };
  if (benchmark) {
    // The encoder alone: no file reading or writing inside the timed part.
    constexpr int kRuns = 3;
    constexpr double kPercent = 100.0;
    double best = 0.0;
    std::size_t size = 0;
    for (int run = 0; run < kRuns; ++run) {
      const auto started = std::chrono::steady_clock::now();
      size = encode().size();
      const double elapsed =
          std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
      best = run == 0 ? elapsed : std::min(best, elapsed);
    }
    const double seconds = static_cast<double>(samples.size()) /
                           (static_cast<double>(wave.format.channels) * wave.format.sample_rate);
    const std::string line = std::format(
        "{:.1f} s of audio in {:.3f} s: {:.0f}x real time, {:.3f}% of a core live; {:.2f}% of PCM\n", seconds,
        best, seconds / best, kPercent * best / seconds,
        kPercent * static_cast<double>(size) / static_cast<double>(wave.data.size()));
    (void)std::fputs(line.c_str(), stdout);
    return 0;
  }
  const std::vector<std::byte> encoded = encode();

  std::ofstream out(std::filesystem::path(arguments[1]), std::ios::binary);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes to the stream's char type
  out.write(reinterpret_cast<const char*>(encoded.data()), static_cast<std::streamsize>(encoded.size()));
  if (!out) {
    throw std::runtime_error("cannot write the output file");
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const std::span<char*> raw(argv, static_cast<std::size_t>(argc));
    std::vector<std::string_view> arguments;
    for (const char* argument : raw.subspan(raw.empty() ? 0 : 1)) {
      arguments.emplace_back(argument);
    }
    return run(arguments);
  } catch (const std::exception& error) {
    // C stdio here: iostream output can itself throw, and nothing may escape main().
    (void)std::fputs("foc_flac: ", stderr);
    (void)std::fputs(error.what(), stderr);
    (void)std::fputs("\n", stderr);
  } catch (...) {
    (void)std::fputs("foc_flac: unknown error\n", stderr);
  }
  return 1;
}
