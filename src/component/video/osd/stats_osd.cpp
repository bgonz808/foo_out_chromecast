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
#include <string_view>
#include <utility>

#include "core/diagnostics/own_threads.h"
#include "core/sound/adaptive_shed.h"

namespace foc::video {
namespace {

// In canvas units (1920 x 1080 whatever the picture's size).
constexpr float kMargin = 16.0F;  // from the place's corner
constexpr float kPad = 12.0F;
constexpr float kWidth = 560.0F;
constexpr float kLine = 28.0F;
constexpr float kGap = 6.0F;
constexpr float kGraph = 80.0F;
constexpr float kColumnGap = 2.0F;
constexpr float kRound = 8.0F;
constexpr float kTextSize = 22.0F;
constexpr float kSmallSize = 16.0F;
constexpr float kLabelLeft = 4.0F;  // the graph's top label, inside it
constexpr float kLabelTop = 2.0F;
constexpr float kHeight = (2.0F * kPad) + (5.0F * kLine) + (2.0F * kGap) + kGraph;
constexpr float kMargins = 2.0F * kMargin;
constexpr float kPads = 2.0F * kPad;

constexpr std::uint32_t kText = 0xE8EAF0;
constexpr std::uint32_t kDim = 0x9AA1B0;
constexpr std::uint32_t kLossless = 0x5B9BD5;
constexpr std::uint32_t kFinest = 0xF2C94C;   // level 1
constexpr std::uint32_t kDeepest = 0xEB5757;  // the last level
constexpr float kGround = 0.6F;               // the panel's black, how opaque
constexpr float kRule = 0.35F;                // the graph's top and bottom lines

constexpr std::uint32_t kTenths = 10;
constexpr std::uint32_t kThousand = 1000;
constexpr std::uint32_t kHundred = 100;
constexpr std::uint8_t kNoNoise = 0xFF;  // (SoundSecond::noise_under)

// Appends to `words` from `at` on (as far as it holds), the end returned.
template <std::size_t Room, typename... Args>
std::size_t put(std::array<wchar_t, Room>& words, std::size_t at, std::wformat_string<Args...> format,
                Args&&... args) {
  const auto room = static_cast<std::ptrdiff_t>(words.size() - std::min(at, words.size()));
  const auto result = std::format_to_n(words.begin() + static_cast<std::ptrdiff_t>(at), room, format,
                                       std::forward<Args>(args)...);
  return at + static_cast<std::size_t>(std::min(result.size, room));
}

// A level's colour: lossless blue, then from yellow (the finest) to red (the deepest).
D2D1_COLOR_F level_colour(std::uint8_t level) {
  if (level == 0) {
    return D2D1::ColorF(kLossless);
  }
  constexpr unsigned kChannel = 0xFF;
  constexpr unsigned kLevels = sound::AdaptiveShed::kLevels;
  const float share =
      static_cast<float>(std::min<unsigned>(level, kLevels) - 1) / static_cast<float>(kLevels - 1);
  const auto mix = [share](unsigned shift) {
    const auto from = static_cast<float>((kFinest >> shift) & kChannel);
    const auto to = static_cast<float>((kDeepest >> shift) & kChannel);
    return (from + ((to - from) * share)) / static_cast<float>(kChannel);
  };
  constexpr unsigned kRed = 16;
  constexpr unsigned kGreen = 8;
  return D2D1::ColorF(mix(kRed), mix(kGreen), mix(0));
}

// "2.1" for 2100 microseconds.
struct Milliseconds {
  std::uint32_t whole = 0;
  std::uint32_t tenths = 0;
};
Milliseconds milliseconds(std::uint32_t micros) {
  constexpr std::uint32_t kHundredMicros = 100;
  const std::uint32_t tenths = (micros + (kHundredMicros / 2)) / kHundredMicros;
  return {.whole = tenths / kTenths, .tenths = tenths % kTenths};
}

std::uint64_t ticks(const FILETIME& time) noexcept {
  constexpr unsigned kHighShift = 32;
  return (static_cast<std::uint64_t>(time.dwHighDateTime) << kHighShift) | time.dwLowDateTime;
}

}  // namespace

void StatsOsd::take(Line& line, const std::array<wchar_t, kLineRoom>& made, std::size_t length) {
  if (std::wstring_view(made.data(), length) != line.text()) {
    std::copy_n(made.begin(), length, line.words.begin());
    line.length = length;
    line.layout.Reset();
    changed_ = true;
  }
}

void StatsOsd::set_figures(const SoundNow& sound, const Picture& picture) {
  take_sound(sound);
  take_picture(picture);
  take_visualiser(picture);
  take_resources();
  std::array<wchar_t, kLineRoom> made{};
  const std::size_t length = sound.pcm_kbps != 0 ? put(made, 0, L"{} kbit/s", sound.pcm_kbps) : 0;
  take(top_, made, length);
  if (sound.seconds != seconds_ || sound.seconds_known != seconds_known_ || sound.pcm_kbps != pcm_kbps_) {
    seconds_ = sound.seconds;
    seconds_known_ = sound.seconds_known;
    pcm_kbps_ = sound.pcm_kbps;
    changed_ = true;
  }
}

void StatsOsd::take_sound(const SoundNow& sound) {
  std::array<wchar_t, kLineRoom> made{};
  std::size_t length = 0;
  if (!sound.known) {
    length = put(made, 0, L"Sound: no FLAC figures");
  } else {
    length = sound.level == 0 ? put(made, 0, L"Lossless") : put(made, 0, L"Level {}", sound.level);
    length = put(made, length, L" · {} kbit/s", sound.kbps);
    if (sound.variable_blocks) {
      length = put(made, length, L" · blocks of {}", sound.block);
    }
  }
  take(sound_, made, length);

  length = 0;
  if (sound.known) {
    // The bits the sound uses, from under its headroom down to the kept ones (as the Codec page).
    const std::uint32_t used = sound.kept_tenths - std::min(sound.headroom_tenths, sound.kept_tenths);
    const auto edge = [&sound](std::uint32_t tenths_down) {
      return ((sound.bits * kTenths) - tenths_down + (kTenths / 2)) / kTenths;
    };
    length = sound.kept_tenths == 0 ? put(made, 0, L"silence")
                                    : put(made, 0, L"{}.{} bits ({}–{})", used / kTenths, used % kTenths,
                                          edge(sound.headroom_tenths), edge(sound.kept_tenths));
    if (sound.level != 0 && sound.noise_under != kNoNoise) {
      length = put(made, length, L" · {} dB margin", sound.noise_under);
    }
  }
  take(bits_, made, length);
}

void StatsOsd::take_picture(const Picture& picture) {
  std::array<wchar_t, kLineRoom> made{};
  std::size_t length = 0;
  if (picture.height != 0) {
    const std::uint32_t rounded = picture.kbps + (kHundred / 2);
    length =
        put(made, 0, L"{}{}, {} · {}p{} · {}.{} Mbit/s", picture.hevc ? L"HEVC" : L"H.264",
            picture.ten_bit ? L" 10-bit" : L"", picture.hardware ? L"hardware" : L"software", picture.height,
            picture.frames_per_second, rounded / kThousand, (rounded % kThousand) / kHundred);
    if (picture.quantiser_tenths != 0) {
      length = put(made, length, L" · QP {}", (picture.quantiser_tenths + (kTenths / 2)) / kTenths);
    }
    if (picture.stride > 1) {
      length = put(made, length, L" · 1 frame in {}", picture.stride);
    }
  }
  take(picture_, made, length);
}

void StatsOsd::take_visualiser(const Picture& picture) {
  std::array<wchar_t, kLineRoom> made{};
  std::size_t length = 0;
  if (picture.wanted != 0) {
    const Milliseconds draw = milliseconds(picture.draw_us);
    const Milliseconds encode = milliseconds(picture.encode_us);
    length = put(made, 0, L"Visualizer {} of {} new · draws {}.{} ms · encode {}.{} ms", picture.new_pictures,
                 picture.wanted, draw.whole, draw.tenths, encode.whole, encode.tenths);
    constexpr std::uint32_t kWhole = 8;
    if (picture.draw_eighths < kWhole) {
      length = put(made, length, L" · at {}/8 size", picture.draw_eighths);
    }
  }
  take(visual_, made, length);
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
  std::array<wchar_t, kLineRoom> made{};
  std::size_t length = 0;
  if (read_at_ != 0 && now > read_at_ && process >= process_ticks_ && own >= own_ticks_) {
    // Of one processor, as the Resources page: 100 ns ticks over the milliseconds between.
    constexpr std::uint64_t kTicksPerPercentMs = 100;  // (10'000 ticks a ms / 100 %)
    const std::uint64_t took = (now - read_at_) * kTicksPerPercentMs;
    length = put(made, 0, L"CPU {}% · ours {}%", (process - process_ticks_ + (took / 2)) / took,
                 (std::min(own - own_ticks_, process - process_ticks_) + (took / 2)) / took);
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the extended form of the same structure
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
                             sizeof(memory)) != 0) {
      constexpr std::uint64_t kMegabyte = std::uint64_t{1} << 20U;
      length = put(made, length, L" · {} MB", memory.PrivateUsage / kMegabyte);
    }
  }
  process_ticks_ = process;
  own_ticks_ = own;
  read_at_ = now;
  take(machine_, made, length);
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
    small_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
  }
  return brush_ != nullptr || context.CreateSolidColorBrush(D2D1::ColorF(kText), &brush_) >= 0;
}

void StatsOsd::say(ID2D1DeviceContext& context, Line& line, IDWriteTextFormat& format, D2D1_RECT_F place,
                   std::uint32_t colour) {
  if (line.length == 0) {
    return;
  }
  if (line.layout == nullptr &&
      text_factory_->CreateTextLayout(line.words.data(), static_cast<UINT32>(line.length), &format,
                                      place.right - place.left, place.bottom - place.top, &line.layout) < 0) {
    return;
  }
  brush_->SetColor(D2D1::ColorF(colour));
  brush_->SetOpacity(1.0F);
  context.DrawTextLayout(D2D1::Point2F(place.left, place.top), line.layout.Get(), brush_.Get());
}

void StatsOsd::graph(ID2D1DeviceContext& context, D2D1_RECT_F place) {
  // The top (the rate uncompressed) and the bottom, faint.
  brush_->SetColor(D2D1::ColorF(kDim));
  brush_->SetOpacity(kRule);
  context.DrawLine(D2D1::Point2F(place.left, place.top), D2D1::Point2F(place.right, place.top), brush_.Get());
  context.DrawLine(D2D1::Point2F(place.left, place.bottom), D2D1::Point2F(place.right, place.bottom),
                   brush_.Get());
  brush_->SetOpacity(1.0F);
  // A column a second, the newest at the right.
  constexpr auto kColumns = static_cast<float>(SoundNow::kSeconds);
  const float pitch = (place.right - place.left + kColumnGap) / kColumns;
  const float top = static_cast<float>(std::max<std::uint32_t>(pcm_kbps_, 1));
  const std::size_t known = std::min<std::size_t>(seconds_known_, seconds_.size());
  for (std::size_t index = seconds_.size() - known; index < seconds_.size(); ++index) {
    const SoundSecond& second = seconds_.at(index);
    if (second.kbps == 0) {
      continue;
    }
    const float share = std::min(static_cast<float>(second.kbps) / top, 1.0F);
    const float left = place.left + (static_cast<float>(index) * pitch);
    const float height = std::max(share * (place.bottom - place.top), 1.0F);
    brush_->SetColor(level_colour(second.level));
    context.FillRectangle(D2D1::RectF(left, place.bottom - height, left + pitch - kColumnGap, place.bottom),
                          brush_.Get());
  }
}

void StatsOsd::paint(ID2D1DeviceContext& context, D2D1_RECT_F area, bool /*picture*/) {
  changed_ = false;
  if (!prepare(context)) {
    return;
  }
  const float width = std::min(kWidth, area.right - area.left - kMargins);
  if (width <= kPads || area.bottom - area.top < kHeight + kMargin) {
    return;  // (no room)
  }
  const D2D1_RECT_F panel{.left = area.right - kMargin - width,
                          .top = area.top + kMargin,
                          .right = area.right - kMargin,
                          .bottom = area.top + kMargin + kHeight};
  brush_->SetColor(D2D1::ColorF(0x000000U, kGround));
  brush_->SetOpacity(1.0F);
  context.FillRoundedRectangle(D2D1::RoundedRect(panel, kRound, kRound), brush_.Get());
  const float left = panel.left + kPad;
  const float right = panel.right - kPad;
  float top = panel.top + kPad;
  say(context, sound_, *format_.Get(), D2D1::RectF(left, top, right, top + kLine), kText);
  top += kLine;
  say(context, bits_, *format_.Get(), D2D1::RectF(left, top, right, top + kLine), kDim);
  top += kLine + kGap;
  graph(context, D2D1::RectF(left, top, right, top + kGraph));
  say(context, top_, *small_.Get(), D2D1::RectF(left + kLabelLeft, top + kLabelTop, right, top + kLine),
      kDim);
  top += kGraph + kGap;
  say(context, picture_, *format_.Get(), D2D1::RectF(left, top, right, top + kLine), kText);
  top += kLine;
  say(context, visual_, *format_.Get(), D2D1::RectF(left, top, right, top + kLine), kDim);
  top += kLine;
  say(context, machine_, *format_.Get(), D2D1::RectF(left, top, right, top + kLine), kDim);
}

}  // namespace foc::video
