#include "stats_osd.h"

#include <SDK/foobar2000.h>

#include <Psapi.h>
#include <d2d1_1.h>
#include <d2d1helper.h>
#include <dwrite.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string_view>
#include <utility>

#include "core/attributes.h"
#include "core/diagnostics/own_heap.h"
#include "core/diagnostics/own_threads.h"
#include "core/sound/adaptive_shed.h"

namespace foc::video {
namespace {

// In canvas units (1920 x 1080 whatever the picture's size). Sized for a television: small, as an
// overlay's figures are, and crisp at 1080p.
constexpr float kMargin = 16.0F;  // from the place's corner
constexpr float kPad = 10.0F;
constexpr std::array<float, 3> kColumnWidths{360.0F, 410.0F, 510.0F};
constexpr float kColumnGap = 18.0F;
constexpr float kRow = 20.0F;
constexpr float kTextSize = 16.0F;
constexpr float kNameSize = 12.5F;   // a section's name
constexpr float kSmallSize = 12.0F;  // a graph's top and key
constexpr float kNameTab = 66.0F;    // where a line's words start, after its section's name
constexpr float kGraphGap = 4.0F;    // over a graph
constexpr float kGraph = 30.0F;
constexpr float kKeyGap = 2.0F;  // under a graph, its key
constexpr float kKeyRow = 15.0F;
constexpr float kTopRoom = 36.0F;  // right of a graph: its top's figure
constexpr float kTopGap = 4.0F;
constexpr float kTopRaise = 8.0F;
constexpr float kBarGap = 2.0F;
constexpr float kTopMark = 3.0F;  // along the sound graph's top, a second the shed read lower
constexpr float kQuantiserWidth = 1.5F;
constexpr float kRound = 8.0F;
constexpr float kGraphLines = 4.0F;  // the audio's and the video's (StatsOsd::kColumnLines)
constexpr float kRestLines = 7.0F;
constexpr float kGraphColumn = (kGraphLines * kRow) + kGraphGap + kGraph + kKeyGap + kKeyRow;
constexpr float kRestColumn = kRestLines * kRow;
constexpr float kPads = 2.0F * kPad;
constexpr float kMargins = 2.0F * kMargin;
constexpr float kHeight = kPads + std::max(kGraphColumn, kRestColumn);

constexpr std::uint32_t kText = 0xE8EAF0;
constexpr std::uint32_t kDim = 0x969DAC;
constexpr std::uint32_t kAccent = 0x7FB2F0;
constexpr std::uint32_t kWarn = 0xF2C94C;
constexpr std::uint32_t kLossless = 0x5B9BD5;
constexpr std::uint32_t kFinest = 0xF2C94C;   // level 1
constexpr std::uint32_t kDeepest = 0xEB5757;  // the last level
constexpr std::uint32_t kVideoBar = 0x5A82BE;
constexpr std::uint32_t kQuantiserLine = kWarn;
constexpr std::uint32_t kGround = 0x080A0E;
constexpr float kGroundOpacity = 0.85F;  // the panel's
constexpr float kLinePad = 5.0F;         // a line's ground, past its words each side
constexpr float kLineRound = 4.0F;
constexpr float kLineInset = 1.0F;  // its top and bottom inside the line's row: the rows' grounds apart
constexpr float kRule = 0.35F;      // a graph's top and bottom lines, the columns' dividers

constexpr unsigned kLevels = sound::AdaptiveShed::kLevels;
constexpr std::uint32_t kTenths = 10;
constexpr std::uint32_t kThousand = 1000;
constexpr std::uint32_t kPercent = 100;
constexpr std::uint8_t kNoNoise = 0xFF;   // (SoundSecond::noise_under)
constexpr double kCoarsest = 510.0;       // the quantizer's coarsest (51), in tenths
constexpr std::size_t kNameRoom = 64;     // the visualizer's name: wide characters read
constexpr std::size_t kNameShown = 24;    // and shown
constexpr std::uint32_t kTop = 0xC08BF0;  // the shed's top under a master's cut: its words, the graph's marks
constexpr wchar_t kFigureSpace = 0x2007;  // as wide as a digit (Segoe UI's ten digits are one width)
constexpr std::uint8_t kNarrowSeconds = 30;
constexpr std::size_t kFigureRoom = 24;  // a figure's characters
constexpr std::uint32_t kDimWords = 0;   // (in_slot: no colour of its own)

// The figures that change, each with its room (OsdSlot).
enum class Slot : std::uint8_t {
  SampleRate,
  Bits,
  Block,
  Top,
  Rate,
  Share,
  Used,
  Edges,
  Noise,
  Target,
  VideoRate,
  Peak,
  Ceiling,
  Quantiser,
  QuantiserRange,
  SinceKey,
  Drawn,
  NewPictures,
  Still,
  Draw,
  Take,
  Layout,
  Convert,
  Encode,
  Held,
  Waits,
  OnDevice,
  Buffer,
  Ahead,
  Delivery,
  Spread,
  SpreadShare,
  HeldUp,
  Total,
  Queued,
  Link,
  Processor,
  Ours,
  Private,
  Heap,
  Allocations,
  Count
};
static_assert(static_cast<std::size_t>(Slot::Count) <= kOsdSlots);

OsdSlot& at(OsdSlots& slots FOC_LIFETIMEBOUND, Slot slot) {
  return slots.at(static_cast<std::size_t>(slot));
}

// Appends to `words` (as far as they hold).
template <typename... Args>
void plain(OsdWords& words, std::wformat_string<Args...> format, Args&&... args) {
  const std::size_t at = std::min<std::size_t>(words.length, words.text.size());
  const auto room = static_cast<std::ptrdiff_t>(words.text.size() - at);
  const auto result = std::format_to_n(words.text.begin() + static_cast<std::ptrdiff_t>(at), room, format,
                                       std::forward<Args>(args)...);
  words.length = static_cast<std::uint32_t>(at + static_cast<std::size_t>(std::min(result.size, room)));
}

// What was appended since `from` in a colour of its own.
void mark(OsdWords& words, std::uint32_t from, std::uint32_t colour, bool strong) {
  if (words.length > from && words.span_count < words.spans.size()) {
    words.spans.at(words.span_count) = OsdSpan{.from = static_cast<std::uint16_t>(from),
                                               .length = static_cast<std::uint8_t>(words.length - from),
                                               .strong = static_cast<std::uint8_t>(strong ? 1 : 0),
                                               .colour = colour};
    ++words.span_count;
  }
}

template <typename... Args>
void coloured(OsdWords& words, std::uint32_t colour, std::wformat_string<Args...> format, Args&&... args) {
  const std::uint32_t from = words.length;
  plain(words, format, std::forward<Args>(args)...);
  mark(words, from, colour, false);
}

// A figure: bright, the words around it dim.
template <typename... Args>
void figure(OsdWords& words, std::wformat_string<Args...> format, Args&&... args) {
  coloured(words, kText, format, std::forward<Args>(args)...);
}

// `made` in its room: figure spaces before it to the slot's width (so what follows stays put), the slot
// widened at once or narrowed after kNarrowSeconds of narrower figures; in `colour` (kDimWords: none).
void in_slot(OsdWords& words, OsdSlot& slot, std::wstring_view made, std::uint32_t colour) {
  const auto length = static_cast<std::uint8_t>(std::min(made.size(), kFigureRoom));
  if (length >= slot.width || ++slot.narrower_for >= kNarrowSeconds) {
    slot.width = length;
    slot.narrower_for = 0;
  }
  const std::uint32_t from = words.length;
  for (std::uint8_t pad = length; pad < slot.width && words.length < words.text.size(); ++pad) {
    words.text.at(words.length) = kFigureSpace;
    ++words.length;
  }
  plain(words, L"{}", made.substr(0, length));
  if (colour != kDimWords) {
    mark(words, from, colour, false);
  }
}

// A figure in its room, in `colour`.
template <typename... Args>
void slotted(OsdWords& words, OsdSlot& slot, std::uint32_t colour, std::wformat_string<Args...> format,
             Args&&... args) {
  std::array<wchar_t, kFigureRoom> room{};
  const auto made = std::format_to_n(room.begin(), static_cast<std::ptrdiff_t>(room.size()), format,
                                     std::forward<Args>(args)...);
  const auto length = static_cast<std::size_t>(std::min<std::ptrdiff_t>(made.size, std::ssize(room)));
  in_slot(words, slot, std::wstring_view(room.data(), length), colour);
}

// A figure in its room, bright.
template <typename... Args>
void number(OsdWords& words, OsdSlot& slot, std::wformat_string<Args...> format, Args&&... args) {
  slotted(words, slot, kText, format, std::forward<Args>(args)...);
}

// `value` in `unit`s to a tenth ("8.1") in its room, as a figure or dim.
void tenths(OsdWords& words, OsdSlot& slot, std::uint64_t value, std::uint32_t unit, bool lit) {
  const std::uint64_t rounded = ((value * kTenths) + (unit / 2)) / unit;
  slotted(words, slot, lit ? kText : kDimWords, L"{}.{}", rounded / kTenths, rounded % kTenths);
}

// The same where it does not change often (a graph's top).
void tenths(OsdWords& words, std::uint64_t value, std::uint32_t unit, bool lit) {
  const std::uint64_t rounded = ((value * kTenths) + (unit / 2)) / unit;
  const std::uint32_t from = words.length;
  plain(words, L"{}.{}", rounded / kTenths, rounded % kTenths);
  if (lit) {
    mark(words, from, kText, false);
  }
}

// A line's start: its section's name, if any, then the step to where its words start.
void section(OsdWords& words, std::wstring_view name) {
  if (!name.empty()) {
    const std::uint32_t from = words.length;
    plain(words, L"{}", name);
    mark(words, from, kAccent, true);
  }
  plain(words, L"\t");
}

// A level's colour: lossless blue, then from yellow (the finest) to red (the deepest).
std::uint32_t level_colour(std::uint8_t level) {
  if (level == 0) {
    return kLossless;
  }
  constexpr std::uint32_t kChannel = 0xFF;
  const int step = static_cast<int>(std::min<unsigned>(level, kLevels)) - 1;
  constexpr int kSteps = static_cast<int>(kLevels) - 1;
  const auto mix = [step](unsigned shift) {
    const auto from = static_cast<int>((kFinest >> shift) & kChannel);
    const auto to = static_cast<int>((kDeepest >> shift) & kChannel);
    return static_cast<std::uint32_t>(from + (((to - from) * step) / kSteps)) << shift;
  };
  constexpr unsigned kRed = 16;
  constexpr unsigned kGreen = 8;
  return mix(kRed) | mix(kGreen) | mix(0);
}

// The picture graph's top: the next of 1, 2, 5 times a power of ten (kbit/s) at or over `kbps`.
std::uint32_t scale_over(std::uint32_t kbps) {
  constexpr std::uint32_t kFirst = 100;
  constexpr std::uint32_t kLast = 100'000'000;
  constexpr std::array<std::uint32_t, 3> kTimes{1, 2, 5};
  for (std::uint32_t step = kFirst; step <= kLast; step *= kTenths) {
    for (const std::uint32_t times : kTimes) {
      if (step * times >= kbps) {
        return step * times;
      }
    }
  }
  return kbps;
}

std::wstring_view effort_word(std::uint32_t effort) {
  // The encoders' three levels: 0-32, 33-66, 67-100.
  constexpr std::uint32_t kBalanced = 33;
  constexpr std::uint32_t kBetter = 67;
  if (effort < kBalanced) {
    return L"Faster";
  }
  return effort < kBetter ? L"Balanced" : L"Better";
}

std::wstring_view codec_name(const StatsOsd::Picture& picture) {
  if (!picture.hevc) {
    return L"H.264";
  }
  return picture.ten_bit ? L"HEVC 10-bit" : L"HEVC";
}

// The encoder's maker, from its name (none if it does not say).
std::wstring_view maker(std::string_view encoder) {
  constexpr std::array<std::pair<std::string_view, std::wstring_view>, 4> kMakers{
      {{"Intel", L"Intel"}, {"NVIDIA", L"NVIDIA"}, {"AMD", L"AMD"}, {"Qualcomm", L"Qualcomm"}}};
  for (const auto& [name, said] : kMakers) {
    if (encoder.find(name) != std::string_view::npos) {
      return said;
    }
  }
  return {};
}

// A UTF-8 name as wide characters into `room` (cut short).
std::wstring_view widen(std::string_view name, std::span<wchar_t> room) {
  const int bytes = static_cast<int>(std::min(name.size(), room.size()));
  const int size = static_cast<int>(room.size());
  // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): its length is given, it is not read to a zero
  const int made = MultiByteToWideChar(CP_UTF8, 0, name.data(), bytes, room.data(), size);
  return {room.data(), static_cast<std::size_t>(std::max(made, 0))};
}

// The sound's rate uncompressed at the track's own bits (a 16-bit track in a 24-bit stream: 16); the
// stream's where foobar2000 tells none (a lossy format).
std::uint32_t source_kbps(const SoundNow& sound) noexcept {
  const std::uint32_t source = sound.source_bits;
  if (source == 0 || source >= sound.bits) {
    return sound.pcm_kbps;
  }
  return static_cast<std::uint32_t>(((std::uint64_t{sound.pcm_kbps} * source) + (sound.bits / 2)) /
                                    sound.bits);
}

void audio_format(OsdWords& words, OsdSlots& slots, const SoundNow& sound, const DeliveryNow& delivery) {
  section(words, L"AUDIO");
  if (!sound.known) {
    plain(words, L"no FLAC figures");
    return;
  }
  plain(words, L"FLAC · ");
  if (delivery.sample_rate != 0) {
    tenths(words, at(slots, Slot::SampleRate), delivery.sample_rate, kThousand, true);
    plain(words, L" kHz · ");
  }
  // (The track's own bits where foobar2000 tells them; else those the samples fill.)
  const std::uint32_t source =
      sound.source_bits != 0 ? sound.source_bits : (sound.source_tenths + (kTenths / 2)) / kTenths;
  if (source != 0 && source < sound.bits) {
    number(words, at(slots, Slot::Bits), L"{}", source);
    plain(words, L" of {}-bit", sound.bits);
  } else {
    number(words, at(slots, Slot::Bits), L"{}", sound.bits);
    plain(words, L"-bit");
  }
}

void audio_level(OsdWords& words, OsdSlots& slots, const SoundNow& sound) {
  section(words, {});
  if (!sound.known) {
    return;
  }
  if (sound.level == 0) {
    coloured(words, kLossless, L"Lossless");
  } else {
    coloured(words, level_colour(sound.level), L"Level {}", static_cast<unsigned>(sound.level));
    plain(words, L" of {}", kLevels);
  }
  plain(words, L" · blocks of ");
  number(words, at(slots, Slot::Block), L"{}", sound.block);
  if (sound.level != 0 && sound.top_hz < sound.ceiling_hz) {
    constexpr std::uint32_t kHundred = 100;
    const std::uint32_t hundreds = (sound.top_hz + (kHundred / 2)) / kHundred;
    plain(words, L" · reads to ");
    slotted(words, at(slots, Slot::Top), kTop, L"{}.{}k", hundreds / kTenths, hundreds % kTenths);
  }
}

void audio_rate(OsdWords& words, OsdSlots& slots, const SoundNow& sound) {
  section(words, {});
  if (!sound.known) {
    return;
  }
  number(words, at(slots, Slot::Rate), L"{}", sound.kbps);
  plain(words, L" kbit/s");
  if (const std::uint32_t whole = source_kbps(sound); whole != 0) {
    plain(words, L" · ");
    number(words, at(slots, Slot::Share), L"{}%", ((sound.kbps * kPercent) + (whole / 2)) / whole);
    plain(words, L" of {} uncompressed", whole);
  }
}

// The bits the sound uses, from under its headroom down to the kept ones (as the Codec page), and how
// far under the music the shed's noise stays.
void audio_bits(OsdWords& words, OsdSlots& slots, const SoundNow& sound) {
  section(words, {});
  if (!sound.known) {
    return;
  }
  if (sound.kept_tenths == 0) {
    plain(words, L"silence");
    return;
  }
  const std::uint32_t used = sound.kept_tenths - std::min(sound.headroom_tenths, sound.kept_tenths);
  const auto edge = [&sound](std::uint32_t tenths_down) {
    return ((sound.bits * kTenths) - std::min(tenths_down, sound.bits * kTenths) + (kTenths / 2)) / kTenths;
  };
  number(words, at(slots, Slot::Used), L"{}.{}", used / kTenths, used % kTenths);
  plain(words, L" bits (");
  slotted(words, at(slots, Slot::Edges), kDimWords, L"{}–{}", edge(sound.headroom_tenths),
          edge(sound.kept_tenths));
  plain(words, L")");
  if (sound.level != 0 && sound.noise_under != kNoNoise) {
    plain(words, L" · noise ");
    number(words, at(slots, Slot::Noise), L"{} dB", static_cast<unsigned>(sound.noise_under));
    plain(words, L" under");
  }
}

void video_header(OsdWords& words, const StatsOsd::Picture& picture) {
  section(words, L"VIDEO");
  if (picture.height == 0) {
    plain(words, L"starting");
    return;
  }
  plain(words, L"{} · ", codec_name(picture));
  if (const std::wstring_view made_by = maker(picture.encoder); !made_by.empty()) {
    plain(words, L"{} ", made_by);
  }
  plain(words, L"{} · ", picture.hardware ? L"hardware" : L"software");
  figure(words, L"{}p{}", picture.height, picture.frames_per_second);
}

const wchar_t* mode_word(RateControl rate) noexcept {
  if (rate == RateControl::CappedQuality) {
    return L"max";
  }
  return rate == RateControl::ConstantBitrate ? L"constant" : L"variable";
}

void references_said(OsdWords& words, const StatsOsd::Picture& picture) {
  const std::uint32_t references = picture.references_now != 0 ? picture.references_now : picture.references;
  if (references == 0) {
    plain(words, L"refs auto");
  } else {
    plain(words, L"{} refs", references);
  }
}

void video_mode(OsdWords& words, OsdSlots& slots, const StatsOsd::Picture& picture) {
  section(words, {});
  switch (picture.rate_control) {
    case RateControl::CappedQuality:
      plain(words, L"quality {} · ", picture.quality);
      [[fallthrough]];
    case RateControl::ConstantBitrate:
    case RateControl::VariableBitrate:
      plain(words, L"{} ", mode_word(picture.rate_control));
      tenths(words, at(slots, Slot::Target), picture.target_kbps, kThousand, true);
      plain(words, L" Mbit/s");
      break;
    case RateControl::Quality:
      plain(words, L"quality ");
      number(words, at(slots, Slot::Target), L"{}", picture.quality);
      break;
  }
  plain(words, L" · {} · ", effort_word(picture.effort));
  references_said(words, picture);
}

void video_rate(OsdWords& words, OsdSlots& slots, const StatsOsd::Picture& picture, std::uint32_t kbps,
                std::uint32_t peak) {
  section(words, {});
  tenths(words, at(slots, Slot::VideoRate), kbps, kThousand, true);
  plain(words, L" Mbit/s · peak ");
  tenths(words, at(slots, Slot::Peak), peak, kThousand, true);
  if (picture.ceiling_kbps != 0) {
    plain(words, L" · ceiling ");
    tenths(words, at(slots, Slot::Ceiling), picture.ceiling_kbps, kThousand, false);
  }
}

// The quantizer this second (mean, finest to coarsest), the frames since a keyframe, the rate guard's
// hand when it takes over.
void video_quantiser(OsdWords& words, OsdSlots& slots, const StatsOsd::Picture& picture,
                     const VideoStats& stats) {
  section(words, {});
  const std::uint32_t mean = stats.quantiser_tenths_seconds_ago(0);
  if (mean == 0) {
    plain(words, L"QP not said");
  } else {
    plain(words, L"QP ");
    number(words, at(slots, Slot::Quantiser), L"{}", (mean + (kTenths / 2)) / kTenths);
    const std::uint32_t least = stats.quantiser_least_seconds_ago(0);
    const std::uint32_t most = stats.quantiser_most_seconds_ago(0);
    if (most > least) {
      plain(words, L" (");
      number(words, at(slots, Slot::QuantiserRange), L"{}–{}", least, most);
      plain(words, L")");
    }
  }
  plain(words, L" · key every {} s, ", picture.keyframe_seconds);
  number(words, at(slots, Slot::SinceKey), L"{}", picture.since_keyframe);
  plain(words, L" frames ago");
  if (picture.guard_holding) {
    coloured(words, kWarn, L" · guard holding");
  } else if (picture.guard_quantiser != 0 && picture.rate_control != RateControl::CappedQuality) {
    // (Quality VBR: the guard's quantizer is the mode itself, the QP at the line's start.)
    coloured(words, kWarn, L" · guard QP {}", picture.guard_quantiser);
  }
}

void visual_line(OsdWords& words, OsdSlots& slots, const StatsOsd::Picture& picture) {
  section(words, L"VISUAL");
  std::array<wchar_t, kNameRoom> room{};
  const std::wstring_view name = widen(picture.visualiser, room);
  if (!name.empty()) {
    plain(words, L"{} · ", name.substr(0, kNameShown));
  }
  plain(words, L"{}", picture.visual_whole ? L"whole" : L"own");
  if (picture.drawn_width != 0) {
    plain(words, L" ");
    number(words, at(slots, Slot::Drawn), L"{}×{}", picture.drawn_width, picture.drawn_height);
  }
  plain(words, L" · ");
  number(words, at(slots, Slot::NewPictures), L"{}/{}", picture.new_pictures, picture.wanted);
  plain(words, L" new · still ");
  number(words, at(slots, Slot::Still), L"{} ms", picture.still_ms);
}

// Each stage's mean a frame.
void stage_line(OsdWords& words, OsdSlots& slots, const StatsOsd::Picture& picture) {
  section(words, L"FRAME");
  constexpr std::array<std::wstring_view, 5> kStages{L"draw ", L" · take ", L" · layout ", L" · conv ",
                                                     L" · enc "};
  const std::array<std::uint32_t, kStages.size()> micros{picture.draw_us, picture.take_us, picture.layout_us,
                                                         picture.convert_us, picture.encode_us};
  constexpr std::array<Slot, kStages.size()> kRooms{Slot::Draw, Slot::Take, Slot::Layout, Slot::Convert,
                                                    Slot::Encode};
  for (std::size_t stage = 0; stage < kStages.size(); ++stage) {
    plain(words, L"{}", kStages.at(stage));
    tenths(words, at(slots, kRooms.at(stage)), micros.at(stage), kThousand, true);
  }
  // (Their sum of the time a frame has.)
  plain(words, L" · ");
  tenths(words, at(slots, Slot::Total),
         std::uint64_t{picture.draw_us} + picture.take_us + picture.layout_us + picture.convert_us +
             picture.encode_us,
         kThousand, true);
  if (picture.frames_per_second != 0) {
    constexpr std::uint32_t kMicrosPerSecond = 1'000'000;
    plain(words, L" of ");
    tenths(words, kMicrosPerSecond / picture.frames_per_second, kThousand, false);
  }
  plain(words, L" ms");
}

void pace_line(OsdWords& words, OsdSlots& slots, const StatsOsd::Picture& picture) {
  section(words, L"PACE");
  if (picture.stride <= 1) {
    figure(words, L"full rate");
  } else {
    figure(words, L"1 frame in {}", picture.stride);
    plain(words, L" ({})", picture.link_stride ? L"link" : L"encoder");
  }
  plain(words, L" · encoder ");
  if (picture.encoder_pace == 0) {
    plain(words, L"keeps up");
  } else {
    coloured(words, kWarn, L"{}/s", picture.encoder_pace);
  }
  plain(words, L" · held ");
  number(words, at(slots, Slot::Held), L"{}", picture.held);
  plain(words, L" · waits ");
  number(words, at(slots, Slot::Waits), L"{} ms", picture.waited_ms);
}

void memory_line(OsdWords& words, OsdSlots& slots, std::uint64_t private_bytes, const own_heap::Figures& heap,
                 std::uint64_t allocations) {
  constexpr std::uint64_t kMegabyte = std::uint64_t{1} << 20U;
  section(words, L"MEMORY");
  number(words, at(slots, Slot::Private), L"{} MB", private_bytes / kMegabyte);
  plain(words, L" · our heap ");
  number(words, at(slots, Slot::Heap), L"{} MB",
         static_cast<std::uint64_t>(std::max<std::int64_t>(heap.bytes, 0)) / kMegabyte);
  plain(words, L" · allocs ");
  number(words, at(slots, Slot::Allocations), L"{}/s", allocations);
}

// The connection's round trip in the last second: its mean, how far the readings lay to either side
// (of the mean too), and a delivery held up well past it.
void link_round_trip(OsdWords& words, OsdSlots& slots, const DeliveryNow& delivery) {
  plain(words, L"RTT ");
  if (delivery.round_trip_us == 0) {
    plain(words, L"–");
    return;
  }
  if (delivery.round_trip_us < kThousand) {  // (a wired or local link: under a millisecond)
    number(words, at(slots, Slot::Delivery), L"{}", delivery.round_trip_us);
    plain(words, L" ±");
    number(words, at(slots, Slot::Spread), L"{}", delivery.round_trip_spread_us);
    plain(words, L" µs (");
  } else {
    tenths(words, at(slots, Slot::Delivery), delivery.round_trip_us, kThousand, true);
    plain(words, L" ±");
    tenths(words, at(slots, Slot::Spread), delivery.round_trip_spread_us, kThousand, true);
    plain(words, L" ms (");
  }
  number(words, at(slots, Slot::SpreadShare), L"{}%",
         ((std::uint64_t{delivery.round_trip_spread_us} * kPercent) + (delivery.round_trip_us / 2)) /
             delivery.round_trip_us);
  plain(words, L")");
  constexpr std::uint32_t kHeldUpFromMs = 100;  // a send held up this long past the round trip is told
  const std::uint32_t round_trip_ms = (delivery.round_trip_us + delivery.round_trip_spread_us) / kThousand;
  if (delivery.delay_observed && delivery.last_delay_ms >= round_trip_ms + kHeldUpFromMs) {
    coloured(words, kWarn, L" · stalled ");
    number(words, at(slots, Slot::HeldUp), L"{} ms", delivery.last_delay_ms);
  }
}

std::uint64_t ticks(const FILETIME& time) noexcept {
  constexpr unsigned kHighShift = 32;
  return (static_cast<std::uint64_t>(time.dwHighDateTime) << kHighShift) | time.dwLowDateTime;
}

}  // namespace

StatsOsd::StatsOsd(bool per_line) : per_line_(per_line) {
  // The graphs' keys, as they stay.
  OsdWords key{};
  coloured(key, kLossless, L"■");
  plain(key, L" lossless  ");
  for (unsigned level = 1; level <= kLevels; ++level) {  // (one strip: numbered each, it overran the column)
    coloured(key, level_colour(static_cast<std::uint8_t>(level)), L"■");
  }
  plain(key, L" 1–{} · kbit/s, 30 s", kLevels);
  audio_key_.words = key;
  key = {};
  coloured(key, kVideoBar, L"■");
  plain(key, L" Mbit/s  ");
  coloured(key, kQuantiserLine, L"▬");
  plain(key, L" QP, finer up · 30 s");
  video_key_.words = key;
}

void StatsOsd::take(Line& line, const OsdWords& made) {
  if (made != line.words) {
    line.words = made;
    line.layout.Reset();
    changed_ = true;
  }
}

void StatsOsd::set_figures(const SoundNow& sound, const DeliveryNow& delivery, const Picture& picture,
                           const VideoStats& stats) {
  take_sound(sound, delivery);
  take_picture(picture, stats);
  take_graphs(sound, picture, stats);
  take_delivery(delivery, picture);
  take_frames(picture);
  take_resources();
}

void StatsOsd::take_sound(const SoundNow& sound, const DeliveryNow& delivery) {
  std::array<OsdWords, kColumnLines> made{};
  audio_format(made.at(0), slots_, sound, delivery);
  audio_level(made.at(1), slots_, sound);
  audio_rate(made.at(2), slots_, sound);
  audio_bits(made.at(3), slots_, sound);
  for (std::size_t line = 0; line < kColumnLines; ++line) {
    take(audio_.at(line), made.at(line));
  }
}

void StatsOsd::take_picture(const Picture& picture, const VideoStats& stats) {
  std::uint32_t peak = 0;
  for (std::size_t ago = 0; ago < std::min<std::uint64_t>(stats.seconds(), kSeconds); ++ago) {
    peak = std::max(peak, stats.kbps_seconds_ago(ago));
  }
  std::array<OsdWords, kColumnLines> made{};
  video_header(made.at(0), picture);
  video_mode(made.at(1), slots_, picture);
  video_rate(made.at(2), slots_, picture, stats.kbps_seconds_ago(0), peak);
  video_quantiser(made.at(3), slots_, picture, stats);
  for (std::size_t line = 0; line < kColumnLines; ++line) {
    take(video_.at(line), made.at(line));
  }
}

void StatsOsd::take_graphs(const SoundNow& sound, const Picture& picture, const VideoStats& stats) {
  OsdWords top{};
  const std::uint32_t whole = source_kbps(sound);
  if (whole != 0) {
    plain(top, L"{}", whole);
  }
  take(audio_top_, top);
  constexpr std::uint32_t kHundred = 100;
  const std::uint32_t ceiling = (sound.ceiling_hz + (kHundred / 2)) / kHundred;
  if (sound.seconds != seconds_ || sound.seconds_known != seconds_known_ || whole != pcm_kbps_ ||
      ceiling != ceiling_hundreds_) {
    seconds_ = sound.seconds;
    seconds_known_ = sound.seconds_known;
    pcm_kbps_ = whole;
    ceiling_hundreds_ = ceiling;
    changed_ = true;
  }

  std::array<std::uint32_t, kSeconds> kbps{};
  std::array<std::uint32_t, kSeconds> quantiser{};
  for (std::size_t ago = 0; ago < std::min<std::uint64_t>(stats.seconds(), kSeconds); ++ago) {
    kbps.at(kSeconds - 1 - ago) = stats.kbps_seconds_ago(ago);
    quantiser.at(kSeconds - 1 - ago) = stats.quantiser_tenths_seconds_ago(ago);
  }
  const std::uint32_t target = picture.rate_control == RateControl::Quality ? 0 : picture.target_kbps;
  const std::uint32_t scale = scale_over(std::max(*std::ranges::max_element(kbps), target));
  if (kbps != video_kbps_ || quantiser != video_quantiser_ || scale != video_scale_kbps_ ||
      target != video_target_kbps_) {
    video_kbps_ = kbps;
    video_quantiser_ = quantiser;
    video_scale_kbps_ = scale;
    video_target_kbps_ = target;
    changed_ = true;
  }
  top = {};
  if (scale % kThousand == 0) {
    plain(top, L"{}", scale / kThousand);
  } else {
    tenths(top, scale, kThousand, false);
  }
  take(video_top_, top);
}

void StatsOsd::take_delivery(const DeliveryNow& delivery, const Picture& picture) {
  OsdWords tv{};
  section(tv, L"TV");
  if (delivery.sample_rate == 0) {
    plain(tv, L"no sound");
  } else {
    plain(tv, L"on device ");
    tenths(tv, at(slots_, Slot::OnDevice), delivery.on_device_ms, kThousand, true);
    plain(tv, L" of ");
    tenths(tv, at(slots_, Slot::Buffer), delivery.buffer_ms, kThousand, false);
    plain(tv, L" s");
  }
  if (picture.playing) {
    plain(tv, L" · picture ");
    const std::int64_t ahead = picture.ahead_ms;
    tenths(tv, at(slots_, Slot::Ahead), static_cast<std::uint64_t>(ahead >= 0 ? ahead : -ahead), kThousand,
           true);
    plain(tv, L" s {}", ahead >= 0 ? L"ahead" : L"behind");
  }
  take(rest_.at(0), tv);

  OsdWords link{};
  section(link, L"LINK");
  link_round_trip(link, slots_, delivery);
  plain(link, L" · plugin holds ");
  tenths(link, at(slots_, Slot::Queued), delivery.waiting_ms, kThousand, true);
  plain(link, L" s");
  if (picture.link_percent != 0) {
    plain(link, L" · carries ");
    number(link, at(slots_, Slot::Link), L"{}%", picture.link_percent);
  }
  take(rest_.at(1), link);
}

void StatsOsd::take_frames(const Picture& picture) {
  OsdWords made{};
  visual_line(made, slots_, picture);
  take(rest_.at(2), made);
  made = {};
  stage_line(made, slots_, picture);
  take(rest_.at(3), made);
  made = {};
  pace_line(made, slots_, picture);
  take(rest_.at(4), made);
}

void StatsOsd::take_resources() {
  FILETIME created{};
  FILETIME exited{};
  FILETIME kernel{};
  FILETIME user{};
  const std::uint64_t now = GetTickCount64();
  const std::uint64_t process = GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user) != 0
                                    ? ticks(kernel) + ticks(user)
                                    : 0;
  const std::uint64_t own = own_threads::figures().ticks;
  const own_heap::Figures heap = own_heap::figures();
  OsdWords processor{};
  OsdWords memory{};
  section(processor, L"CPU");
  if (read_at_ != 0 && now > read_at_ && process >= process_ticks_ && own >= own_ticks_ &&
      heap.allocations >= allocations_) {
    // Of one processor, as the Resources page: 100 ns ticks over the milliseconds between.
    constexpr std::uint64_t kTicksPerPercentMs = 100;  // (10'000 ticks a ms / 100 %)
    constexpr std::uint64_t kMillisPerSecond = 1000;
    const std::uint64_t took = (now - read_at_) * kTicksPerPercentMs;
    number(processor, at(slots_, Slot::Processor), L"{}%", (process - process_ticks_ + (took / 2)) / took);
    plain(processor, L" · ours ");
    number(processor, at(slots_, Slot::Ours), L"{}%",
           (std::min(own - own_ticks_, process - process_ticks_) + (took / 2)) / took);
    plain(processor, L" (of one core)");
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the extended form of the same structure
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                             sizeof(counters)) != 0) {
      memory_line(memory, slots_, counters.PrivateUsage, heap,
                  ((heap.allocations - allocations_) * kMillisPerSecond) / (now - read_at_));
    }
  }
  process_ticks_ = process;
  own_ticks_ = own;
  allocations_ = heap.allocations;
  read_at_ = now;
  take(rest_.at(5), processor);
  take(rest_.at(6), memory);
}

bool StatsOsd::prepare(ID2D1DeviceContext& context) {
  if (text_factory_ == nullptr) {
    // IDWriteFactory (dwrite.h offers it only through a compiler extension).
    constexpr GUID kTextFactoryId = {
        0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};
    Microsoft::WRL::ComPtr<IUnknown> made;
    const auto format = [this](float size, Microsoft::WRL::ComPtr<IDWriteTextFormat>& into) {
      return text_factory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                             DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"",
                                             &into) >= 0;
    };
    if (DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, kTextFactoryId, &made) < 0 ||
        made.As(&text_factory_) < 0 || !format(kTextSize, format_) || !format(kSmallSize, small_)) {
      text_factory_.Reset();
      return false;
    }
    format_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_->SetIncrementalTabStop(kNameTab);
    small_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
  }
  return paint_ != nullptr || context.CreateSolidColorBrush(D2D1::ColorF(kText), &paint_) >= 0;
}

ID2D1SolidColorBrush* StatsOsd::brush(ID2D1DeviceContext& context, std::uint32_t colour) {
  for (std::size_t index = 0; index < brush_count_; ++index) {
    if (brushes_.at(index).colour == colour) {
      return brushes_.at(index).brush.Get();
    }
  }
  if (brush_count_ == brushes_.size()) {
    return brushes_.front().brush.Get();  // (more colours than kept: the first)
  }
  Brush& made = brushes_.at(brush_count_);
  if (context.CreateSolidColorBrush(D2D1::ColorF(colour), &made.brush) < 0) {
    return nullptr;
  }
  made.colour = colour;
  ++brush_count_;
  return made.brush.Get();
}

void StatsOsd::say(ID2D1DeviceContext& context, Line& line, IDWriteTextFormat& format, D2D1_RECT_F place) {
  const OsdWords& words = line.words;
  if (words.length == 0) {
    return;
  }
  if (line.layout == nullptr) {
    if (text_factory_->CreateTextLayout(words.text.data(), words.length, &format, place.right - place.left,
                                        place.bottom - place.top, &line.layout) < 0) {
      return;
    }
    for (const OsdSpan& span :
         std::span(words.spans).first(std::min<std::size_t>(words.span_count, OsdWords::kSpans))) {
      const DWRITE_TEXT_RANGE range{.startPosition = span.from, .length = span.length};
      if (ID2D1SolidColorBrush* colour = brush(context, span.colour); colour != nullptr) {
        line.layout->SetDrawingEffect(colour, range);
      }
      if (span.strong != 0) {
        line.layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, range);
        line.layout->SetFontSize(kNameSize, range);
      }
    }
    if (line.layout->GetMetrics(&line.metrics) < 0) {
      line.metrics = {};
    }
  }
  if (per_line_) {
    ground(context, line, place);
  }
  if (ID2D1SolidColorBrush* dim = brush(context, kDim); dim != nullptr) {
    context.DrawTextLayout(D2D1::Point2F(place.left, place.top), line.layout.Get(), dim);
  }
}

void StatsOsd::ground(ID2D1DeviceContext& context, const Line& line, D2D1_RECT_F place) {
  if (line.metrics.width <= 0.0F) {
    return;
  }
  // A line without a section's name starts at its tab.
  const float start = line.words.text.front() == L'\t' ? kNameTab : line.metrics.left;
  const float tall = std::min(line.metrics.top + line.metrics.height, place.bottom - place.top);
  ground(context, D2D1::RectF(place.left + start - kLinePad, place.top + kLineInset,
                              place.left + line.metrics.left + line.metrics.width + kLinePad,
                              place.top + tall - kLineInset));
}

void StatsOsd::ground(ID2D1DeviceContext& context, D2D1_RECT_F behind) {
  paint_->SetColor(D2D1::ColorF(kGround));
  paint_->SetOpacity(1.0F);
  context.FillRoundedRectangle(D2D1::RoundedRect(behind, kLineRound, kLineRound), paint_.Get());
}

void StatsOsd::frame_graph(ID2D1DeviceContext& context, D2D1_RECT_F place) {
  paint_->SetColor(D2D1::ColorF(kDim));
  paint_->SetOpacity(kRule);
  context.DrawLine(D2D1::Point2F(place.left, place.top), D2D1::Point2F(place.right, place.top), paint_.Get());
  context.DrawLine(D2D1::Point2F(place.left, place.bottom), D2D1::Point2F(place.right, place.bottom),
                   paint_.Get());
  paint_->SetOpacity(1.0F);
}

void StatsOsd::sound_graph(ID2D1DeviceContext& context, D2D1_RECT_F place) {
  // A column a second, the newest at the right; its top the rate uncompressed.
  const float pitch = (place.right - place.left + kBarGap) / static_cast<float>(kSeconds);
  const auto top = static_cast<float>(std::max<std::uint32_t>(pcm_kbps_, 1));
  const std::size_t known = std::min<std::size_t>(seconds_known_, seconds_.size());
  for (std::size_t index = seconds_.size() - known; index < seconds_.size(); ++index) {
    const SoundSecond& second = seconds_.at(index);
    if (second.kbps == 0) {
      continue;
    }
    const float share = std::min(static_cast<float>(second.kbps) / top, 1.0F);
    const float left = place.left + (static_cast<float>(index) * pitch);
    const float height = std::max(share * (place.bottom - place.top), 1.0F);
    paint_->SetColor(D2D1::ColorF(level_colour(second.level)));
    context.FillRectangle(D2D1::RectF(left, place.bottom - height, left + pitch - kBarGap, place.bottom),
                          paint_.Get());
    if (second.top_hundreds != 0 && second.top_hundreds < ceiling_hundreds_) {
      // (The shed read under its top this second: a master's cut. The level line says how far.)
      paint_->SetColor(D2D1::ColorF(kTop));
      context.FillRectangle(D2D1::RectF(left, place.top, left + pitch - kBarGap, place.top + kTopMark),
                            paint_.Get());
    }
  }
}

void StatsOsd::picture_graph(ID2D1DeviceContext& context, D2D1_RECT_F place) {
  // The rate a second, a column each, the newest at the right; the target a faint line; the quantizer
  // a line over them, finer up (0 at the top, 51 at the bottom).
  const float pitch = (place.right - place.left + kBarGap) / static_cast<float>(kSeconds);
  const auto scale = static_cast<float>(std::max<std::uint32_t>(video_scale_kbps_, 1));
  const float height = place.bottom - place.top;
  paint_->SetColor(D2D1::ColorF(kVideoBar));
  for (std::size_t index = 0; index < kSeconds; ++index) {
    const std::uint32_t kbps = video_kbps_.at(index);
    if (kbps == 0) {
      continue;
    }
    const float tall = std::max(std::min(static_cast<float>(kbps) / scale, 1.0F) * height, 1.0F);
    const float left = place.left + (static_cast<float>(index) * pitch);
    context.FillRectangle(D2D1::RectF(left, place.bottom - tall, left + pitch - kBarGap, place.bottom),
                          paint_.Get());
  }
  if (video_target_kbps_ != 0) {
    const float level =
        place.bottom - (std::min(static_cast<float>(video_target_kbps_) / scale, 1.0F) * height);
    paint_->SetColor(D2D1::ColorF(kText));
    paint_->SetOpacity(kRule);
    context.DrawLine(D2D1::Point2F(place.left, level), D2D1::Point2F(place.right, level), paint_.Get());
    paint_->SetOpacity(1.0F);
  }
  paint_->SetColor(D2D1::ColorF(kQuantiserLine));
  bool drawn = false;
  D2D1_POINT_2F last{};
  for (std::size_t index = 0; index < kSeconds; ++index) {
    const std::uint32_t quantiser = video_quantiser_.at(index);
    if (quantiser == 0) {
      drawn = false;
      continue;
    }
    const D2D1_POINT_2F point{
        .x = place.left + (static_cast<float>(index) * pitch) + ((pitch - kBarGap) / 2.0F),
        .y = place.top +
             (std::min(static_cast<float>(static_cast<double>(quantiser) / kCoarsest), 1.0F) * height)};
    if (drawn) {
      context.DrawLine(last, point, paint_.Get(), kQuantiserWidth);
    }
    last = point;
    drawn = true;
  }
}

void StatsOsd::column(ID2D1DeviceContext& context, std::span<Line> lines, D2D1_RECT_F place) {
  float top = place.top;
  for (Line& line : lines) {
    say(context, line, *format_.Get(), D2D1::RectF(place.left, top, place.right, top + kRow));
    top += kRow;
  }
}

void StatsOsd::graph_column(ID2D1DeviceContext& context, std::span<Line> lines, D2D1_RECT_F place,
                            bool sound) {
  column(context, lines, place);
  const float top = place.top + (static_cast<float>(lines.size()) * kRow) + kGraphGap;
  const D2D1_RECT_F graph{
      .left = place.left + kNameTab, .top = top, .right = place.right - kTopRoom, .bottom = top + kGraph};
  if (per_line_) {
    ground(context, D2D1::RectF(graph.left - kLinePad, graph.top - kLinePad, graph.right + kLinePad,
                                graph.bottom + kLineInset));
  }
  frame_graph(context, graph);
  if (sound) {
    sound_graph(context, graph);
  } else {
    picture_graph(context, graph);
  }
  say(context, sound ? audio_top_ : video_top_, *small_.Get(),
      D2D1::RectF(graph.right + kTopGap, graph.top - kTopRaise, place.right, graph.top + kRow));
  say(context, sound ? audio_key_ : video_key_, *small_.Get(),
      D2D1::RectF(graph.left, graph.bottom + kKeyGap, place.right, graph.bottom + kKeyGap + kKeyRow));
}

void StatsOsd::paint(ID2D1DeviceContext& context, D2D1_RECT_F area, bool /*picture*/) {
  changed_ = false;
  if (!prepare(context)) {
    return;
  }
  // As many columns as fit, from the left.
  const float room = area.right - area.left - kMargins;
  float width = kPads - kColumnGap;
  std::size_t columns = 0;
  for (const float column_width : kColumnWidths) {
    if (width + kColumnGap + column_width > room) {
      break;
    }
    width += kColumnGap + column_width;
    ++columns;
  }
  if (columns == 0 || area.bottom - area.top < kHeight + kMargin) {
    return;  // (no room)
  }
  const D2D1_RECT_F panel{.left = area.right - kMargin - width,
                          .top = area.top + kMargin,
                          .right = area.right - kMargin,
                          .bottom = area.top + kMargin + kHeight};
  if (!per_line_) {
    paint_->SetColor(D2D1::ColorF(kGround, kGroundOpacity));
    paint_->SetOpacity(1.0F);
    context.FillRoundedRectangle(D2D1::RoundedRect(panel, kRound, kRound), paint_.Get());
  }
  float left = panel.left + kPad;
  for (std::size_t index = 0; index < columns; ++index) {
    const float right = left + kColumnWidths.at(index);
    const D2D1_RECT_F place{
        .left = left, .top = panel.top + kPad, .right = right, .bottom = panel.bottom - kPad};
    if (index > 0 && !per_line_) {  // (per line, no rule over the picture between the columns)
      const float between = left - (kColumnGap / 2.0F);
      paint_->SetColor(D2D1::ColorF(kDim));
      paint_->SetOpacity(kRule);
      context.DrawLine(D2D1::Point2F(between, place.top), D2D1::Point2F(between, place.bottom), paint_.Get());
      paint_->SetOpacity(1.0F);
    }
    if (index == 0) {
      graph_column(context, audio_, place, true);
    } else if (index == 1) {
      graph_column(context, video_, place, false);
    } else {
      column(context, rest_, place);
    }
    left = right + kColumnGap;
  }
}

}  // namespace foc::video
