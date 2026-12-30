// foc_flac - encodes a PCM WAV file with the project's FLAC encoder.
//
//   foc_flac [--short | --variable [--every S]] [--keep N | --level N] <input.wav> <output.flac>
//   foc_flac [...] bench <input.wav>    times the encoder alone
//
//   --short     512-frame blocks, not 4096
//   --variable  frames numbered by sample (FLAC's variable block size): 4096-frame blocks while
//               lossless, 512 while shed
//   --every S   with --variable and --level: the shed off, then on, in turns of S seconds
//   --keep N    the sound shed to at most N bits a sample (core/sound/bit_shed.h)
//   --level N   the sound shed as much as it hides, level 1 (finest) to 11, in 512-frame blocks
//               (core/sound/adaptive_shed.h)
//   --top HZ    with --level: the top of what the shed reads (16000, the default; 14000, 12000)
//   --flat      with --level: its rounding noise left flat, not shaped
//   --then S N  with --level: from S seconds on, level N (a running stream's Apply: retune_shed)
//
// For verification, not for use: the output is decoded with the reference decoder
// and compared with the input, sample for sample (shed: within the dither's reach).
// The file's stream header gives its length (a stream's says "unknown"), so players show
// its duration and bitrate; its MD5 stays unset.
// Reads 16- and 24-bit PCM, mono or stereo.
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "core/flac/encoder.h"
#include "core/sound/adaptive_shed.h"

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

constexpr unsigned kTwentyFour = 24;

struct Options {
  bool short_blocks = false;
  bool variable_blocks = false;
  unsigned every_seconds = 0;
  unsigned keep_bits = 0;
  unsigned level = 0;
  unsigned top_hz = foc::sound::kShedTopHz;
  bool flat = false;
  bool follow = false;
  unsigned then_seconds = 0;  // (--then)
  unsigned then_level = 0;
};

// A whole number from 0 to `most`, else what `error` says.
unsigned read_number(std::string_view text, unsigned most, const char* error) {
  unsigned value = 0;
  const char* const last = std::to_address(text.end());
  const auto [end, failed] = std::from_chars(std::to_address(text.begin()), last, value);
  if (failed != std::errc() || end != last || value > most) {
    throw std::runtime_error(error);
  }
  return value;
}

// The leading options (--short, --variable, --every S, --keep N, --level N), taken off the front of
// the arguments.
Options read_options(std::span<const std::string_view>& arguments) {
  Options options;
  while (!arguments.empty() && arguments.front().starts_with("--")) {
    constexpr unsigned kMostSeconds = 3600;
    if (arguments.front() == "--short") {
      options.short_blocks = true;
      arguments = arguments.subspan(1);
    } else if (arguments.front() == "--flat") {
      options.flat = true;
      arguments = arguments.subspan(1);
    } else if (arguments.front() == "--follow") {
      options.follow = true;
      arguments = arguments.subspan(1);
    } else if (arguments.front() == "--top" && arguments.size() > 1) {
      constexpr unsigned kMostTop = 24000;
      options.top_hz = read_number(arguments[1], kMostTop, "--top takes Hz, up to 24000");
      arguments = arguments.subspan(2);
    } else if (arguments.front() == "--variable") {
      options.variable_blocks = true;
      arguments = arguments.subspan(1);
    } else if (arguments.front() == "--every" && arguments.size() > 1) {
      options.every_seconds = read_number(arguments[1], kMostSeconds, "--every takes seconds, 0 to 3600");
      arguments = arguments.subspan(2);
    } else if (arguments.front() == "--keep" && arguments.size() > 1) {
      options.keep_bits = read_number(arguments[1], kTwentyFour, "--keep takes a number of bits, 0 to 24");
      arguments = arguments.subspan(2);
    } else if (arguments.front() == "--then" && arguments.size() > 2) {
      options.then_seconds = read_number(arguments[1], kMostSeconds, "--then takes seconds, 0 to 3600");
      options.then_level = read_number(arguments[2], foc::sound::AdaptiveShed::kLevels,
                                       "--then takes an adaptive shed's level, 0 (none) to 11");
      arguments = arguments.subspan(3);
    } else if (arguments.front() == "--level" && arguments.size() > 1) {
      options.level = read_number(arguments[1], foc::sound::AdaptiveShed::kLevels,
                                  "--level takes an adaptive shed's level, 0 (none) to 11");
      arguments = arguments.subspan(2);
    } else {
      break;
    }
  }
  return options;
}

// The stream's length in its header: a stream to a device is written before its end is known and
// says 0 ("unknown"); a file's can be told. STREAMINFO is the first block, after "fLaC" and the
// block's own 4-byte header; its 36-bit sample count ends at its 18th byte.
void set_total_frames(std::vector<std::byte>& stream, std::uint64_t frames) {
  constexpr std::size_t kInfo = 8;
  constexpr std::size_t kCountHigh = kInfo + 13;  // the count's top 4 bits, in this byte's low half
  constexpr std::size_t kCountLow = kInfo + 14;   // its low 32 bits, most significant first
  constexpr std::uint64_t kLargest = (std::uint64_t{1} << 36U) - 1;
  constexpr unsigned kLowHalf = 0x0F;
  constexpr std::byte kHighHalf{0xF0};
  constexpr unsigned kBlockType = 0x7F;  // (the top bit: the last block)
  constexpr unsigned kLowBits = 32;
  constexpr std::array<std::byte, 4> kMarker{std::byte{'f'}, std::byte{'L'}, std::byte{'a'}, std::byte{'C'}};
  if (stream.size() < kCountLow + 4 || !std::equal(kMarker.begin(), kMarker.end(), stream.begin()) ||
      (std::to_integer<unsigned>(stream[4]) & kBlockType) != 0 || frames > kLargest) {
    throw std::runtime_error("no STREAMINFO to give the length in");
  }
  stream[kCountHigh] = (stream[kCountHigh] & kHighHalf) |
                       std::byte{static_cast<unsigned char>((frames >> kLowBits) & kLowHalf)};
  for (std::size_t index = 0; index < 4; ++index) {
    const unsigned shift = (3U - static_cast<unsigned>(index)) * kBitsPerByte;
    stream[kCountLow + index] = std::byte{static_cast<unsigned char>((frames >> shift) & 0xFFU)};
  }
}

int run(std::span<const std::string_view> arguments) {
  constexpr unsigned kSixteen = 16;
  const auto [short_blocks, variable_blocks, every_seconds, keep_bits, level, top_hz, flat, follow,
              then_seconds, then_level] = read_options(arguments);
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
    (void)std::fputs(
        "usage: foc_flac [--short | --variable [--every S]] [--keep N | --level N [--top HZ] [--flat] "
        "[--follow] [--then S N]] <input.wav> <output.flac>\n"
        "       foc_flac [...] bench <input.wav>\n",
        stderr);
    return 2;
  }
  std::ifstream in(std::filesystem::path(arguments[benchmark ? 1 : 0]), std::ios::binary);
  const std::vector<char> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  Wave wave = parse_wave(file);
  wave.format.variable_blocks = variable_blocks;
  wave.format.short_blocks = !variable_blocks && (short_blocks || level != 0);
  wave.format.shed_every = variable_blocks ? every_seconds * wave.format.sample_rate : 0;
  wave.format.shed_tuning = {.top_hz = top_hz, .shaped = !flat, .follows = follow};
  wave.format.keep_bits = static_cast<std::uint8_t>(keep_bits);
  wave.format.shed_level = static_cast<std::uint8_t>(level);
  const unsigned bits = wave.format.bits_per_sample;
  if ((bits != kSixteen && bits != kTwentyFour) || wave.format.channels < 1 || wave.format.channels > 2) {
    throw std::runtime_error("only 16- or 24-bit, mono or stereo");
  }

  // Whole frames only, as bytes: the encoder takes them as they are.
  const std::size_t frame_bytes = std::size_t{bits / kBitsPerByte} * wave.format.channels;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the file's chars as bytes
  const std::span<const std::byte> samples(reinterpret_cast<const std::byte*>(wave.data.data()),
                                           (wave.data.size() / frame_bytes) * frame_bytes);

  const std::size_t then_bytes =
      std::min(std::size_t{then_seconds} * wave.format.sample_rate * frame_bytes, samples.size());
  const auto encode = [&wave, &samples, then_bytes, then_level] {
    foc::FlacEncoder encoder(wave.format);
    std::vector<std::byte> stream = encoder.stream_header();
    if (then_bytes != 0) {
      encoder.write_pcm(samples.first(then_bytes), stream);
      encoder.retune_shed(static_cast<std::uint8_t>(then_level), wave.format.shed_tuning);
    }
    encoder.write_pcm(samples.subspan(then_bytes), stream);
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
    const double seconds =
        static_cast<double>(samples.size()) / (static_cast<double>(frame_bytes) * wave.format.sample_rate);
    const std::string line = std::format(
        "{:.1f} s of audio in {:.3f} s: {:.0f}x real time, {:.3f}% of a core live; {:.2f}% of PCM\n", seconds,
        best, seconds / best, kPercent * best / seconds,
        kPercent * static_cast<double>(size) / static_cast<double>(wave.data.size()));
    (void)std::fputs(line.c_str(), stdout);
    return 0;
  }
  std::vector<std::byte> encoded = encode();
  set_total_frames(encoded, samples.size() / frame_bytes);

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
