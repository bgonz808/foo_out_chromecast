// Playback > Output > Chromecast > Codec: the cast picture's format and how the encoder
// spends its bits. Painted like the other pages (controls.h); edits wait for Apply, and
// a picture already running keeps its settings until its next stream.
#include <SDK/foobar2000.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "charts.h"
#include "component/settings.h"
#include "component/status.h"
#include "component/video/video_board.h"
#include "component/video/video_settings.h"
#include "controls.h"
#include "core/cast/device_levels.h"
#include "core/sound/adaptive_shed.h"
#include "core/video/codec.h"
#include "core/video/encode/level_limits.h"
#include "core/video/encode/video_encoder.h"
#include "live_page.h"
#include "page_ids.h"

namespace foc {
namespace {

using settings::PictureFormat;
using settings::PictureRate;
using settings::PictureSpeed;

// The bitrate's steps (kbit/s); a value kept between two steps moves to the next one.
constexpr std::array<std::uint32_t, 14> kBitrates{1000,  2000,  3000,  4000,  5000,  6000,  8000,
                                                  10000, 12000, 15000, 20000, 25000, 30000, 40000};
constexpr std::uint32_t kQualityStep = 5;
constexpr std::uint32_t kH264Tallest = 1080;  // Chromecast Ultra and 3rd gen: H.264 to 1080p60

// The next step along `ladder` from `value`: up (direction > 0) or down.
std::uint32_t step_along(std::span<const std::uint32_t> ladder, std::uint32_t value, int direction) {
  if (direction > 0) {
    const auto above = std::ranges::upper_bound(ladder, value);
    return above == ladder.end() ? ladder.back() : *above;
  }
  const auto below = std::ranges::lower_bound(ladder, value);
  return below == ladder.begin() ? ladder.front() : *(below - 1);
}

// Where `value` is in `list`; the list's size if it is not there.
template <typename Value, std::size_t Count>
std::size_t index_of(const std::array<Value, Count>& list, Value value) {
  return static_cast<std::size_t>(std::ranges::find(list, value) - list.begin());
}

// Whether this PC has a hardware HEVC encoder that starts (Windows has no software one):
// looked at once a process.
bool hevc_encoder_here() {
  static const bool here = [] {
    const video::EncoderCards cards = video::encoder_cards(video::Codec::Hevc);
    return std::ranges::any_of(std::span(cards.cards).first(cards.count), [](std::uint64_t card) {
      return !video::encoder_refused(card, video::Codec::Hevc);
    });
  }();
  return here;
}

class CodecContent final : public PageContent {
 public:
  CodecContent()
      : kept_(settings::picture_format()),
        edited_(kept_),
        sound_kept_(settings::sound_format()),
        sound_edited_(sound_kept_),
        send_kept_(video_settings::send_picture()),
        send_edited_(send_kept_),
        hevc_here_(hevc_encoder_here()) {}

  int draw(HDC dc, const RECT& area) override {
    const Theme theme = current_theme();
    fill(dc, area, theme.background);
    HGDIOBJ old_font = SelectObject(dc, theme.font);
    Canvas canvas(dc, area, theme);
    hits_.clear();
    rows_on_ = true;
    VideoBoard::instance().snapshot(status_);  // (the picture's heading, and taken)
    audio(canvas);
    picture(canvas);  // (its Video row Off: the picture's rows out of use from there)
    bits(canvas);
    encoder(canvas);
    rows_on_ = true;
    canvas.text("Some changes restart a playing cast where it is: a moment of silence.", true);
    taken(canvas);
    SelectObject(dc, old_font);
    return canvas.height(area);
  }

  bool click(POINT where) override {
    for (const Hit& hit : hits_) {
      if (PtInRect(&hit.place, where) != FALSE) {
        if (hit.pick != nullptr) {
          hit.pick(*this, hit.index);
        } else if (hit.step != nullptr) {
          hit.step(*this, hit.direction);
        } else if (hit.flag != nullptr) {
          *hit.flag = !*hit.flag;
        }
        return true;
      }
    }
    return false;
  }

  bool over_control(POINT where) override {
    return std::ranges::any_of(hits_,
                               [&where](const Hit& hit) { return PtInRect(&hit.place, where) != FALSE; });
  }

  t_uint32 state() override {
    t_uint32 flags = static_cast<t_uint32>(preferences_state::dark_mode_supported) |
                     static_cast<t_uint32>(preferences_state::resettable);
    if (!(edited_ == kept_) || !(sound_edited_ == sound_kept_) || send_edited_ != send_kept_) {
      flags |= static_cast<t_uint32>(preferences_state::changed);
    }
    return flags;
  }

  void apply() override {
    const bool picture_changed = !(kept_ == edited_);
    const bool sound_changed = !(sound_kept_ == sound_edited_);
    const bool send_changed = send_kept_ != send_edited_;
    settings::save_picture_format(edited_);
    settings::save_sound_format(sound_edited_);
    if (send_changed) {
      video_settings::set_send_picture(send_edited_);  // (the preview's menu shows the same)
    }
    kept_ = edited_;
    sound_kept_ = sound_edited_;
    send_kept_ = send_edited_;
    // The send switch comes with a stream: it is started again where it is. The sound's and the
    // picture's settings: a playing cast does the least that works (settings_scope.h: the sound's
    // format and blocks, and most of the picture's, need a new stream; the shed and the gain not).
    if (send_changed) {
      restart_stream_in_place();
    } else if (sound_changed || (picture_changed && send_edited_)) {
      cast_settings_changed();
    }
  }

  void restore_defaults() override {
    edited_ = settings::default_picture_format();
    sound_edited_ = settings::default_sound_format();
  }

 private:
  // What a click does: picks an option of a row, steps a value, or turns a switch. Plain
  // functions and a pointer, not std::function: the places are made again at every
  // painting (once a second), and a std::function too large for its own room is an
  // allocation each.
  using Pick = void (*)(CodecContent& page, std::size_t index);
  using Step = void (*)(CodecContent& page, int direction);

  // A place that answers a click. (The mouse wheel only ever scrolls the page: a row that
  // took it changed codec, quality and the rest by accident while scrolling - the user,
  // 2026-12-05.)
  struct Hit {
    RECT place{};
    Pick pick = nullptr;
    std::size_t index = 0;
    Step step = nullptr;
    int direction = 0;
    bool* flag = nullptr;
  };

  // A row of choices: a click picks one.
  void choice(Canvas& canvas, std::string_view name, std::span<const std::string_view> options,
              std::size_t chosen, Pick pick, bool enabled = true) {
    const bool in_use = enabled && rows_on_;
    controls::choices(canvas, name, options, chosen, in_use,
                      [this, in_use, pick](std::size_t index, const RECT& place) {
                        if (in_use) {
                          hits_.push_back(Hit{.place = place, .pick = pick, .index = index});
                        }
                      });
  }

  void toggle(Canvas& canvas, std::string_view name, std::string_view text, bool& value) {
    const RECT place = controls::toggle(canvas, name, text, value, rows_on_);
    if (rows_on_) {
      hits_.push_back(Hit{.place = place, .flag = &value});
    }
  }

  // A value with steps: a click on - or +.
  void stepper(Canvas& canvas, std::string_view name, std::string_view value, bool enabled, Step step) {
    const std::array<RECT, 3> places = controls::stepper(canvas, name, value, enabled && rows_on_);
    if (!enabled || !rows_on_) {
      return;
    }
    hits_.push_back(Hit{.place = places[0], .step = step, .direction = -1});
    hits_.push_back(Hit{.place = places[2], .step = step, .direction = 1});
  }

  // The sound: its format, depth, rate and level - for every cast, with a picture or not.
  void audio(Canvas& canvas) {
    constexpr std::array<std::string_view, 2> kFormats{"FLAC", "WAV"};
    constexpr std::array<std::string_view, 2> kDepths{"24", "16"};
    constexpr std::array<std::string_view, settings::kSampleRateChoices.size()> kRates{"Track", "44.1", "48",
                                                                                       "88.2", "96"};
    sound_heading(canvas);
    {
      controls::Pair pair(canvas, canvas.line() * kSecondLabelLines);
      choice(canvas, "Format", kFormats, sound_edited_.flac ? 0 : 1,
             [](CodecContent& page, std::size_t index) { page.sound_edited_.flac = index == 0; });
      pair.second();
      choice(canvas, "Bits", kDepths, sound_edited_.sixteen_bits ? 1 : 0,
             [](CodecContent& page, std::size_t index) { page.sound_edited_.sixteen_bits = index == 1; });
    }
    if (!sound_edited_.flac) {
      controls::note(canvas, "A third larger. With a picture, FLAC is used");
    }
    if (sound_edited_.sixteen_bits) {
      controls::note(canvas, "For a device that can't play 24-bit");
    }
    const std::size_t rate = index_of(settings::kSampleRateChoices, sound_edited_.sample_rate);
    choice(canvas, "Rate (kHz)", kRates, rate, [](CodecContent& page, std::size_t index) {
      page.sound_edited_.sample_rate = settings::kSampleRateChoices.at(index);
    });
    if (rate == kRates.size()) {
      controls::note(canvas, say("{} Hz, set in Advanced", sound_edited_.sample_rate));
    }
    stepper(canvas, "Attenuation", say("{} dB", sound_edited_.attenuation_db), true,
            [](CodecContent& page, int direction) {
              const auto moved = static_cast<std::int64_t>(page.sound_edited_.attenuation_db) + direction;
              page.sound_edited_.attenuation_db = static_cast<std::uint32_t>(
                  std::clamp<std::int64_t>(moved, 0, settings::kMostAttenuationDb));
            });
    controls::note(canvas, "Headroom for a device that distorts");
    if (sound_edited_.flac) {
      shedding(canvas);
    }
  }

  static constexpr int kSecondLabelLines = 4;  // a pair's second label (controls::Pair)

  // Audio rate shedding (FLAC): when, how deep and how; and the sound now, while a cast plays.
  void shedding(Canvas& canvas) {
    using settings::RateShed;
    constexpr std::array<std::string_view, 3> kModes{"Off", "Auto", "Force"};
    // Follow first (the first top, lower under a cut), then the tops fixed.
    constexpr std::array<std::string_view, settings::kShedTops.size() + 1> kTops{"Follow", "16k", "14k",
                                                                                 "12k"};
    const RateShed mode = sound_edited_.rate_shed;
    choice(canvas, "Rate shedding", kModes, static_cast<std::size_t>(mode),
           [](CodecContent& page, std::size_t index) {
             page.sound_edited_.rate_shed = static_cast<RateShed>(index);
           });
    if (mode == RateShed::Off) {
      controls::note(canvas, "Always lossless");
    } else if (mode == RateShed::Auto) {
      controls::note(canvas, "Sheds when the link falls short (not built yet: lossless)");
    } else {
      controls::note(canvas, "Always sheds, to Deepest: for testing");
    }
    const bool rows_were = rows_on_;
    rows_on_ = rows_were && mode != RateShed::Off;
    // Its own rows, indented under it, a rule beside them; their controls in the page's column.
    const int outer_left = canvas.left();
    const int outer_labels = canvas.labels();
    const int indent = canvas.line();
    const int group_top = canvas.top();
    canvas.set_sides(outer_left + indent, canvas.right());
    canvas.set_labels(outer_labels - indent);
    stepper(canvas, "Deepest", say("Level {}", sound_edited_.shed_deepest), true,
            [](CodecContent& page, int direction) {
              const auto moved = static_cast<std::int64_t>(page.sound_edited_.shed_deepest) + direction;
              page.sound_edited_.shed_deepest = static_cast<std::uint32_t>(
                  std::clamp<std::int64_t>(moved, 1, sound::AdaptiveShed::kLevels));
            });
    // Each level's noise margin (how far the noise stays under what the music masks) and rate: medians on
    // 12 test clips (512-frame blocks, 2026-12-29; lossless about 1000 kbit/s), the margin rounded to the
    // 5 dB the levels stand apart. From 8 on, audible on purpose (PEAQ ODG medians -0.12 to -2.92).
    constexpr std::array<std::string_view, sound::AdaptiveShed::kLevels> kLevelNotes{
        "55 dB margin · ~720 kbit/s",
        "50 dB margin · ~650 kbit/s",
        "45 dB margin · ~590 kbit/s",
        "40 dB margin · ~540 kbit/s",
        "35 dB margin · ~470 kbit/s · default",
        "30 dB margin · ~410 kbit/s",
        "25 dB margin · ~350 kbit/s",
        "20 dB margin · ~290 kbit/s · faint noise",
        "15 dB margin · ~250 kbit/s · audible noise",
        "10 dB margin · ~210 kbit/s · audible noise",
        "5 dB margin · ~180 kbit/s · annoying noise"};
    const std::uint32_t deepest =
        std::clamp<std::uint32_t>(sound_edited_.shed_deepest, 1, sound::AdaptiveShed::kLevels);
    controls::note(canvas, kLevelNotes.at(deepest - 1));
    const std::size_t top =
        sound_edited_.shed_follows ? 0 : 1 + index_of(settings::kShedTops, sound_edited_.shed_top_hz);
    choice(canvas, "Analysis", kTops, top, [](CodecContent& page, std::size_t index) {
      page.sound_edited_.shed_follows = index == 0;
      page.sound_edited_.shed_top_hz = settings::kShedTops.at(index == 0 ? 0 : index - 1);
    });
    if (sound_edited_.shed_follows) {
      controls::note(canvas, "Follow: reads lower under a master's cut (to 12k)");
    } else if (sound_edited_.shed_top_hz != settings::kShedTops.front()) {
      controls::note(canvas, "Below 16k: sheds more; bright tracks can suffer");
    }
    {
      constexpr std::array<std::string_view, 2> kRoundings{"Plain", "Shaped"};
      constexpr std::array<std::string_view, 2> kBlocks{"Fixed", "Variable"};
      controls::Pair pair(canvas, canvas.line() * kSecondLabelLines);
      choice(canvas, "Rounding", kRoundings, sound_edited_.shed_shaped ? 1 : 0,
             [](CodecContent& page, std::size_t index) { page.sound_edited_.shed_shaped = index == 1; });
      pair.second();
      choice(canvas, "Blocks", kBlocks, sound_edited_.variable_blocks ? 1 : 0,
             [](CodecContent& page, std::size_t index) { page.sound_edited_.variable_blocks = index == 1; });
    }
    if (sound_edited_.variable_blocks) {
      controls::note(canvas, "Long blocks while lossless; may not play everywhere");
      controls::note(canvas, "Only for sound alone, with a stream per track");
    }
    if (sound_now_.known && !sound_now_.note.empty()) {
      controls::note(canvas, sound_now_.note);  // (why the cast's blocks are as they are)
    }
    constexpr int kRuleWidth = 2;
    const int rule = outer_left + (indent / 2) - (kRuleWidth / 2);
    fill(canvas.dc(), RECT{rule, group_top, rule + kRuleWidth, canvas.top() - controls::kGap},
         canvas.theme().track);
    canvas.set_sides(outer_left, canvas.right());
    canvas.set_labels(outer_labels);
    rows_on_ = rows_were;
  }

  // The section's heading; while a FLAC cast plays, on the same line what its sound is now -
  // lossless or shed, its rate, the bits it uses (count and range) - and under it, its bits as a
  // bar and the last 30 s of the bits and of the rate as strips.
  void sound_heading(Canvas& canvas) {
    StatusBoard::instance().sound(sound_now_);
    if (!sound_now_.known) {
      canvas.heading("Audio");
      return;
    }
    // The bits the sound uses: from under the top ones it leaves unused (the headroom) down to the
    // kept ones - their count, and where they lie on the strips' scale (MSB 24 .. LSB 0).
    const std::uint32_t used =
        sound_now_.kept_tenths - std::min(sound_now_.headroom_tenths, sound_now_.kept_tenths);
    const auto edge = [this](std::uint32_t tenths_down) {
      return ((sound_now_.bits * kTenths) - tenths_down + (kTenths / 2)) / kTenths;
    };
    const Line kept = sound_now_.kept_tenths == 0
                          ? Line("silence")
                          : Line("{}.{} bits ({}–{})", used / kTenths, used % kTenths,
                                 edge(sound_now_.headroom_tenths), edge(sound_now_.kept_tenths));
    const Line how = sound_now_.level == 0 ? Line("Lossless") : Line("Level {}", sound_now_.level);
    Line now("{} · {} kbit/s · {}", how, sound_now_.kbps, kept);
    if (sound_now_.level != 0 && sound_now_.noise_under != kNoNoise) {
      now.append(" · noise {} dB under", sound_now_.noise_under);
    }
    const bool lowered = sound_now_.level != 0 && sound_now_.top_hz < sound_now_.ceiling_hz;
    if (lowered) {
      now.append(" · reads to {}", kilohertz(sound_now_.top_hz));
    }
    if (sound_now_.variable_blocks) {
      now.append(" · blocks of {}", sound_now_.block);  // (only then do they change)
    }
    live_heading(canvas, "Audio", now);
    bit_bar(canvas);
    const StripPlace rate = strips(canvas);
    if (sound_now_.follows) {
      top_row(canvas, rate);
      if (lowered) {
        controls::note(canvas, say("Reads to {} for {} s: nothing over it (a master's cut)",
                                   kilohertz(sound_now_.top_hz), sound_now_.lowered_seconds));
      }
    }
  }

  // `hz` in kHz to a tenth: "13.1k".
  [[nodiscard]] static Line kilohertz(std::uint32_t hz) {
    constexpr std::uint32_t kHundred = 100;
    const std::uint32_t hundreds = (hz + (kHundred / 2)) / kHundred;
    return Line("{}.{}k", hundreds / kTenths, hundreds % kTenths);
  }

  // A section's heading with, on its line in the controls' column, what the section does now.
  static void live_heading(Canvas& canvas, std::string_view name, std::string_view now) {
    canvas.advance(canvas.line() / 2);
    const WideLine name_words(name);
    const RECT label{canvas.left(), canvas.top(), canvas.left() + canvas.labels(),
                     canvas.top() + canvas.line()};
    SetTextColor(canvas.dc(), canvas.theme().dim);
    draw_line(canvas.dc(), name_words.data(), name_words.size(), label, DT_SINGLELINE | DT_NOPREFIX);
    const WideLine words(now);
    const RECT place{label.right, label.top, canvas.right(), label.bottom};
    SetTextColor(canvas.dc(), canvas.theme().text);
    draw_line(canvas.dc(), words.data(), words.size(), place, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    canvas.advance(canvas.line() + controls::kGap);
  }

  static constexpr std::uint32_t kTenths = 10;
  static constexpr std::uint8_t kNoNoise = 0xFF;  // (SoundSecond::noise_under)
  // Where the shed's noise margin reaches, in tenths of a bit down from the top: `noise_under` dB
  // (6 a bit) over the kept bits' end, where the noise lies. -1 if there is none.
  [[nodiscard]] static double margin_tenths(std::uint32_t kept_tenths, std::uint8_t noise_under) {
    constexpr double kBitDecibels = 6.020599913279624;  // 20 log10 2
    if (noise_under == kNoNoise || kept_tenths == 0) {
      return -1.0;
    }
    return std::max(static_cast<double>(kept_tenths) - (noise_under * kTenths / kBitDecibels), 0.0);
  }

  // The bits' colours: kept the accent, shed amber, unused (and what is not known) the track.
  struct BitColours {
    COLORREF kept;
    COLORREF shed;
    COLORREF unused;
  };
  [[nodiscard]] static BitColours bit_colours(const Canvas& canvas) {
    constexpr COLORREF kShedOnDark = RGB(214, 150, 70);
    constexpr COLORREF kShedOnLight = RGB(196, 118, 36);
    return {.kept = canvas.theme().accent,
            .shed = ui_config_manager::g_is_dark_mode() ? kShedOnDark : kShedOnLight,
            .unused = canvas.theme().track};
  }

  // Small print in `place`, dim, where `format` puts it (draw_line's).
  static void small_print(Canvas& canvas, std::string_view text, const RECT& place, UINT format) {
    const WideLine words(text);
    draw_line(canvas.dc(), words.data(), words.size(), place, DT_SINGLELINE | DT_NOPREFIX | format);
  }

  // The stream's bits, the top one (MSB) first: a cell a bit - unused over the loudest sample
  // (the headroom), kept, shed, unused under the source's last bit (a 16-bit source's eight) -
  // edges filled for their share; and a key after them, if there is room.
  void bit_bar(Canvas& canvas) const {
    const int tall = canvas.small_line();
    if (!canvas.shown(tall)) {
      canvas.advance(tall + controls::kGap);
      return;
    }
    HDC dc = canvas.dc();
    HGDIOBJ normal = SelectObject(dc, canvas.small_font());
    SetTextColor(dc, canvas.theme().dim);
    const BitColours colours = bit_colours(canvas);
    const int top = canvas.top();
    const int left = canvas.left() + canvas.labels();
    const int gap = canvas.line() / 4;
    small_print(canvas, say("MSB {}b", sound_now_.bits).view(),
                RECT{canvas.left(), top, left - gap, top + tall}, DT_RIGHT | DT_VCENTER);
    constexpr int kSixteenths = 16;
    const int pitch = std::max((canvas.line() * 5) / kSixteenths, 3);  // a cell and a pixel of air
    const auto bits = static_cast<int>(sound_now_.bits);
    // In tenths of a bit down from the top: where the used bits begin, end, and where the shed's end.
    const int headroom = static_cast<int>(sound_now_.headroom_tenths);
    const int kept = static_cast<int>(sound_now_.kept_tenths);
    const int had = static_cast<int>(std::max(sound_now_.source_tenths, sound_now_.kept_tenths));
    const auto ten = static_cast<int>(kTenths);
    for (int bit = 0; bit < bits; ++bit) {
      const RECT cell{left + (bit * pitch), top + 1, left + (bit * pitch) + pitch - 1, top + tall - 1};
      fill(dc, cell, colours.unused);
      // The share of this bit from `from` to `to` (tenths down from the top), in `colour`.
      const auto part = [&](int from, int to, COLORREF colour) {
        const int first = std::clamp(from - (bit * ten), 0, ten);
        const int last = std::clamp(to - (bit * ten), 0, ten);
        if (last > first) {
          const int span = pitch - 1;
          fill(dc,
               RECT{cell.left + ((span * first) / ten), cell.top,
                    cell.left + std::max((span * last) / ten, ((span * first) / ten) + 1), cell.bottom},
               colour);
        }
      };
      part(headroom, kept, colours.kept);
      part(kept, had, colours.shed);
    }
    if (const double reach = margin_tenths(sound_now_.kept_tenths, sound_now_.noise_under);
        sound_now_.level != 0 && reach >= 0.0) {
      const int at = left + static_cast<int>(std::lround(reach * pitch / kTenths));
      fill(dc, RECT{at - 1, top, at + 1, top + tall}, canvas.theme().text);
    }
    int along = left + (bits * pitch) + gap;
    const int lsb = static_cast<int>(controls::text_size(dc, L"0b LSB").cx);
    small_print(canvas, "0b LSB", RECT{along, top, along + lsb, top + tall}, DT_LEFT | DT_VCENTER);
    along += lsb + (canvas.line() / 2);
    // (Unused bits are the track's grey, as nothing is on the other pages' charts: not keyed.)
    // (The margin's mark - the noise's distance under the music - while shedding.)
    const std::array<std::pair<std::string_view, COLORREF>, 3> key{
        {{"kept", colours.kept}, {"shed", colours.shed}, {"margin", canvas.theme().text}}};
    const int square = tall / 2;
    for (const auto& [name, colour] : key) {
      const bool mark = colour == canvas.theme().text;
      if (mark && sound_now_.level == 0) {
        break;
      }
      const int width = square + gap + static_cast<int>(controls::text_size(dc, WideLine(name).view()).cx);
      if (along + width > canvas.right()) {
        break;
      }
      const int middle = top + (tall / 2);
      if (mark) {
        fill(dc,
             RECT{along + (square / 2) - 1, middle - (square / 2), along + (square / 2) + 1,
                  middle - (square / 2) + square},
             colour);
      } else {
        fill(dc, RECT{along, middle - (square / 2), along + square, middle - (square / 2) + square}, colour);
      }
      small_print(canvas, name, RECT{along + square + gap, top, along + width, top + tall},
                  DT_LEFT | DT_VCENTER);
      along += width + (canvas.line() / 2);
    }
    SelectObject(dc, normal);
    canvas.advance(tall + controls::kGap);
  }

  // Where two_strips drew the second strip: its left edge and a column's pitch (0: not drawn).
  struct StripPlace {
    int left = 0;
    int pitch = 0;
  };

  // The last 30 s of the sound, a column a second, oldest left: its bits (the top bit at the top:
  // unused, kept, shed, unused), and its rate (from nothing up to the stream's rate uncompressed).
  StripPlace strips(Canvas& canvas) {
    const BitColours colours = bit_colours(canvas);
    const Line msb("MSB {}b", sound_now_.bits);
    const Line top_rate = thousands(sound_now_.pcm_kbps);
    const auto bits = static_cast<double>(sound_now_.bits) * kTenths;
    return two_strips(
        canvas, {.first_top = msb, .first_bottom = "LSB 0b", .second_top = top_rate, .unit = "kbit/s"},
        sound_now_.seconds_known, [&](bool first, const RECT& column, std::size_t oldest_first) {
          const SoundSecond& second = sound_now_.seconds.at(oldest_first);
          if (first && second.kept_tenths != 0) {
            const double had = std::max(second.source_tenths, second.kept_tenths);
            const int kept_end = down(column, second.kept_tenths / bits);
            fill(canvas.dc(), RECT{column.left, kept_end, column.right, down(column, had / bits)},
                 colours.shed);
            fill(canvas.dc(),
                 RECT{column.left, down(column, second.headroom_tenths / bits), column.right, kept_end},
                 colours.kept);
            if (const double reach = margin_tenths(second.kept_tenths, second.noise_under); reach >= 0.0) {
              const int at = down(column, reach / bits);
              fill(canvas.dc(), RECT{column.left, at - 1, column.right, at + 1}, canvas.theme().text);
            }
          } else if (!first && sound_now_.pcm_kbps != 0) {
            rise(canvas, column, static_cast<double>(second.kbps) / sound_now_.pcm_kbps, colours.kept);
          }
        });
  }

  // Under the rate strip, while the shed's top follows the music: a thin row, a column a second, the
  // accent where it read to its top, amber where it read under it (a master's cut); "top" after it.
  void top_row(Canvas& canvas, const StripPlace& rate) {
    const int line = canvas.small_line();
    if (rate.pitch == 0 || !canvas.shown(line)) {
      canvas.advance(line + controls::kGap);
      return;
    }
    HDC dc = canvas.dc();
    HGDIOBJ normal = SelectObject(dc, canvas.small_font());
    SetTextColor(dc, canvas.theme().dim);
    const BitColours colours = bit_colours(canvas);
    constexpr std::uint32_t kHundred = 100;
    const std::uint32_t ceiling = (sound_now_.ceiling_hz + (kHundred / 2)) / kHundred;
    const int tall = std::max(line / 3, 2);
    const int top = canvas.top() + ((line - tall) / 2);
    const auto seconds = static_cast<int>(kStripSeconds);
    const auto first_known =
        static_cast<int>(kStripSeconds - std::min<std::size_t>(sound_now_.seconds_known, kStripSeconds));
    for (int index = 0; index < seconds; ++index) {
      const SoundSecond& second = sound_now_.seconds.at(static_cast<std::size_t>(index));
      COLORREF colour = canvas.theme().track;  // (not known, or lossless)
      if (index >= first_known && second.top_hundreds != 0) {
        colour = second.top_hundreds < ceiling ? colours.shed : colours.kept;
      }
      const int from = rate.left + (index * rate.pitch);
      fill(dc, RECT{from, top, from + rate.pitch, top + tall}, colour);
    }
    const int right = rate.left + (seconds * rate.pitch);
    const int gap = canvas.line() / 4;
    small_print(canvas, "top", RECT{right + gap, canvas.top(), canvas.right(), canvas.top() + line},
                DT_LEFT | DT_VCENTER);
    SelectObject(dc, normal);
    canvas.advance(line + controls::kGap);
  }

  // `value` with a thousands comma.
  [[nodiscard]] static Line thousands(std::uint32_t value) {
    return value >= kThousand ? Line("{},{:03}", value / kThousand, value % kThousand) : Line("{}", value);
  }
  // Where `share` of the way down `column` is.
  [[nodiscard]] static int down(const RECT& column, double share) {
    return column.top +
           static_cast<int>(std::lround((column.bottom - column.top) * std::clamp(share, 0.0, 1.0)));
  }
  // `column` filled from its foot up to `share` of it.
  static void rise(Canvas& canvas, const RECT& column, double share, COLORREF colour) {
    fill(canvas.dc(),
         RECT{column.left, column.bottom - (down(column, share) - column.top), column.right, column.bottom},
         colour);
  }

  // Two strips side by side, the last kStripSeconds a column a second (oldest left, edge to edge,
  // as the other pages' charts), the track's grey where nothing is known: the first with its
  // axis in the labels' column, the second with its own and its unit after it. `paint(first,
  // column, oldest_first)` fills a known column (the last `known` of them).
  struct StripAxes {
    std::string_view first_top;
    std::string_view first_bottom;
    std::string_view second_top;
    std::string_view unit;
  };
  static constexpr std::size_t kStripSeconds = SoundNow::kSeconds;
  template <typename Paint>
  static StripPlace two_strips(Canvas& canvas, const StripAxes& axes, std::size_t known, const Paint& paint) {
    const int tall = 2 * canvas.line();
    if (!canvas.shown(tall)) {
      canvas.advance(tall + controls::kGap);
      return {};
    }
    HDC dc = canvas.dc();
    HGDIOBJ normal = SelectObject(dc, canvas.small_font());
    SetTextColor(dc, canvas.theme().dim);
    const int top = canvas.top();
    const int bottom = top + tall;
    const int line = canvas.small_line();
    const int left = canvas.left() + canvas.labels();
    const int gap = canvas.line() / 4;
    const int axis =
        static_cast<int>(controls::text_size(dc, WideLine(axes.second_top).view()).cx) + (2 * gap);
    const int unit = static_cast<int>(controls::text_size(dc, WideLine(axes.unit).view()).cx) + gap;
    const int strip = std::max((canvas.right() - left - axis - unit - canvas.line()) / 2, 0);
    const auto seconds = static_cast<int>(kStripSeconds);
    const int pitch = std::max(strip / seconds, 1);
    small_print(canvas, axes.first_top, RECT{canvas.left(), top, left - gap, top + line}, DT_RIGHT | DT_TOP);
    small_print(canvas, axes.first_bottom, RECT{canvas.left(), bottom - line, left - gap, bottom},
                DT_RIGHT | DT_BOTTOM);
    const int second_left = left + (seconds * pitch) + axis + canvas.line();
    small_print(canvas, axes.second_top, RECT{second_left - axis, top, second_left - gap, top + line},
                DT_RIGHT | DT_TOP);
    small_print(canvas, "0", RECT{second_left - axis, bottom - line, second_left - gap, bottom},
                DT_RIGHT | DT_BOTTOM);
    const int second_right = second_left + (seconds * pitch);
    small_print(canvas, axes.unit, RECT{second_right + gap, bottom - line, second_right + unit, bottom},
                DT_LEFT | DT_BOTTOM);
    const auto first_known = static_cast<int>(kStripSeconds - std::min(known, kStripSeconds));
    for (int index = 0; index < seconds; ++index) {
      for (const bool first : {true, false}) {
        const int from = (first ? left : second_left) + (index * pitch);
        const RECT column{from, top, from + pitch, bottom};
        fill(dc, column, canvas.theme().track);
        if (index >= first_known) {
          paint(first, column, static_cast<std::size_t>(index));
        }
      }
    }
    SelectObject(dc, normal);
    canvas.advance(tall + controls::kGap);
    return {.left = second_left, .pitch = pitch};
  }

  // The section's heading; while a picture is cast, on the same line what it is now - its codec
  // and encoder, size and frame rate, the last second's rate and mean quantiser (QP: lower keeps
  // more detail), and how few frames get a new picture if the encoder falls behind - and under
  // it, the last 30 s of the quantiser (finer upward) and of the rate as strips.
  void picture_heading(Canvas& canvas) {
    const VideoStatus& status = status_;
    const video::VideoStats& stats = status.stats;
    if (status.state != "running" || stats.seconds() == 0) {
      canvas.heading("Picture");
      return;
    }
    constexpr std::uint32_t kHundred = 100;
    const std::uint32_t kbps = stats.kbps_seconds_ago(0);
    Line now("{}{}, {} · {}p{} · {}.{} Mbit/s", status.hevc ? "HEVC" : "H.264",
             status.ten_bit ? " 10-bit" : "", status.hardware ? "hardware" : "software", status.height,
             status.frames_per_second, (kbps + (kHundred / 2)) / kThousand,
             ((kbps + (kHundred / 2)) % kThousand) / kHundred);
    if (const std::uint32_t quantiser = stats.quantiser_tenths_seconds_ago(0); quantiser != 0) {
      now.append(" · QP {}", (quantiser + (kTenths / 2)) / kTenths);
    }
    if (status.stride > 1) {
      now.append(" · paced: 1 frame in {} new", status.stride);
    }
    live_heading(canvas, "Picture", now);
    picture_strips(canvas);
  }

  void picture_strips(Canvas& canvas) const {
    constexpr std::uint32_t kFinest = 0;
    constexpr std::uint32_t kCoarsest = 51;  // H.264's and HEVC's at 8 bits
    const video::VideoStats& stats = status_.stats;
    const std::size_t known =
        static_cast<std::size_t>(std::min<std::uint64_t>(stats.seconds(), kStripSeconds));
    // The rate's axis: up to the rate asked for, or the most a second took if more.
    std::uint32_t highest = std::max<std::uint32_t>(status_.kbps, 1);
    for (std::size_t ago = 0; ago < known; ++ago) {
      highest = std::max(highest, stats.kbps_seconds_ago(ago));
    }
    constexpr std::uint32_t kHundred = 100;
    const std::uint32_t tenths = (highest + (kHundred / 2)) / kHundred;
    const Line top_rate = tenths % kTenths == 0 ? Line("{}", tenths / kTenths)
                                                : Line("{}.{}", tenths / kTenths, tenths % kTenths);
    const Line finest("QP {}", kFinest);
    const Line coarsest("{}", kCoarsest);
    const COLORREF colour = canvas.theme().accent;
    two_strips(canvas,
               {.first_top = finest, .first_bottom = coarsest, .second_top = top_rate, .unit = "Mbit/s"},
               known, [&](bool first, const RECT& column, std::size_t oldest_first) {
                 const std::size_t ago = kStripSeconds - 1 - oldest_first;
                 if (first) {
                   const std::uint32_t quantiser = stats.quantiser_tenths_seconds_ago(ago);
                   if (quantiser != 0) {
                     const double coarse = static_cast<double>(quantiser) / (kCoarsest * kTenths);
                     rise(canvas, column, 1.0 - coarse, colour);
                   }
                 } else {
                   rise(canvas, column, static_cast<double>(stats.kbps_seconds_ago(ago)) / highest, colour);
                 }
               });
  }

  static constexpr std::uint32_t kThousand = 1000;

  void picture(Canvas& canvas) {
    constexpr std::array<std::string_view, 4> kSizes{"720p", "1080p", "1440p", "2160p"};
    constexpr std::array<std::string_view, 5> kRates{"24", "25", "30", "50", "60"};
    picture_heading(canvas);
    // Off, H.264, and HEVC where this PC can encode it (or it is the one chosen).
    const bool offer_hevc = hevc_here_ || edited_.hevc;
    const std::array<std::string_view, 3> all{"Off", "H.264", "HEVC"};
    const std::span<const std::string_view> video(all.data(), offer_hevc ? 3U : 2U);
    std::size_t chosen = 1;
    if (!send_edited_) {
      chosen = 0;
    } else if (edited_.hevc) {
      chosen = 2;
    }
    choice(canvas, "Video", video, chosen, [](CodecContent& page, std::size_t index) {
      page.send_edited_ = index != 0;
      if (index != 0) {
        if (page.edited_.hevc != (index == 2)) {
          page.edited_.level = 0;  // (a level is the codec's own: Auto again)
        }
        page.edited_.hevc = index == 2;
      }
    });
    if (!send_edited_) {
      controls::note(canvas, "Sound alone, as to a speaker");
    } else if (edited_.hevc) {
      controls::note(canvas, hevc_here_ ? "Chromecast Ultra, with Google TV, TVs with Cast built in"
                                        : "This PC has no HEVC encoder: choose H.264");
    } else {
      controls::note(canvas, "Every Chromecast");
    }
    if (send_edited_ && edited_.hevc) {
      toggle(canvas, "10-bit", "Fewer bands in smooth shades", edited_.ten_bit);
      if (edited_.ten_bit) {
        controls::note(canvas, "HEVC Main10; 8-bit where the encoder or the device refuses");
      }
    }
    controls::note(canvas, "A device without a screen gets sound alone");
    rows_on_ = send_edited_;
    choice(canvas, "Size", kSizes, index_of(settings::kPictureHeights, edited_.height),
           [](CodecContent& page, std::size_t index) {
             page.edited_.height = settings::kPictureHeights.at(index);
             page.edited_.width = settings::width_for(page.edited_.height);
           });
    if (!edited_.hevc && edited_.height > kH264Tallest) {
      controls::note(canvas, "Most Chromecasts play H.264 to 1080p: use HEVC");
    }
    choice(canvas, "Frames a second", kRates, index_of(settings::kPictureRates, edited_.frames_per_second),
           [](CodecContent& page, std::size_t index) {
             page.edited_.frames_per_second = settings::kPictureRates.at(index);
           });
    toggle(canvas, "Layout", "Cover, text and progress", edited_.layout);
    if (edited_.layout) {
      controls::note(canvas, "Which layout: Render > Layout");
    }
    toggle(canvas, "Zero copy", "Keep pictures on the graphics card", edited_.zero_copy);
    controls::note(canvas, "Render size and effort per visualizer: Render > Visualizers");
    constexpr std::array<std::string_view, 3> kOverlays{"Off", "Panel", "Per line"};
    choice(canvas, "Stats overlay", kOverlays, static_cast<std::size_t>(edited_.stats_overlay),
           [](CodecContent& page, std::size_t index) {
             page.edited_.stats_overlay = static_cast<settings::StatsOverlay>(index);
           });
    if (edited_.stats_overlay != settings::StatsOverlay::Off) {
      controls::note(canvas, "The cast's own figures on the TV, for testing");
    }
  }

  void bits(Canvas& canvas) {
    // Listed with the one to prefer first: the reverse of PictureRate's order (the kept values).
    constexpr std::array<std::string_view, 4> kRateControls{"Quality VBR", "Quality", "Variable", "Constant"};
    constexpr std::size_t kLast = kRateControls.size() - 1;
    canvas.heading("Bits");
    choice(canvas, "Rate control", kRateControls, kLast - static_cast<std::size_t>(edited_.rate),
           [](CodecContent& page, std::size_t index) {
             page.edited_.rate = static_cast<PictureRate>(kLast - index);
           });
    const bool capped = edited_.rate == PictureRate::CappedQuality;
    const bool by_quality = edited_.rate == PictureRate::Quality || capped;
    stepper(canvas, "Bitrate", say("{} kbit/s", edited_.kbps), !by_quality || capped,
            [](CodecContent& page, int direction) {
              page.edited_.kbps = step_along(kBitrates, page.edited_.kbps, direction);
            });
    if (edited_.rate == PictureRate::Variable) {
      controls::note(canvas, say("on average; up to {} kbit/s", edited_.kbps * 2));
    }
    if (capped) {
      controls::note(canvas, "max, per ~1 s");
    }
    stepper(canvas, "Quality", say("{}", edited_.quality), by_quality, [](CodecContent& page, int direction) {
      const auto moved =
          static_cast<std::int64_t>(page.edited_.quality) + (direction * std::int64_t{kQualityStep});
      page.edited_.quality = static_cast<std::uint32_t>(
          std::clamp<std::int64_t>(moved, settings::kLeastQuality, settings::kMostQuality));
    });
    if (by_quality) {
      controls::note(canvas, capped ? "1-100, higher is better; bitrate varies, up to the max"
                                    : "1-100, higher is better; the bitrate follows the picture");
    }
  }

  void encoder(Canvas& canvas) {
    constexpr std::array<std::string_view, 3> kSpeeds{"Faster", "Balanced", "Better"};
    constexpr std::array<std::string_view, 7> kKeyframes{"1 s", "2 s", "4 s", "8 s", "15 s", "30 s", "60 s"};
    constexpr std::array<std::string_view, 5> kReferences{"Auto", "1", "2", "3", "4"};
    canvas.heading("Encoder");
    choice(
        canvas, "Effort", kSpeeds, static_cast<std::size_t>(edited_.speed),
        [](CodecContent& page, std::size_t index) { page.edited_.speed = static_cast<PictureSpeed>(index); });
    choice(canvas, "Keyframe every", kKeyframes,
           index_of(settings::kKeyframeChoices, edited_.keyframe_seconds),
           [](CodecContent& page, std::size_t index) {
             page.edited_.keyframe_seconds = settings::kKeyframeChoices.at(index);
           });
    toggle(canvas, "At new cover", "A keyframe; the interval restarts", edited_.key_at_cover);
    choice(canvas, "References", kReferences, std::min<std::size_t>(edited_.references, kReferences.size()),
           [](CodecContent& page, std::size_t index) {
             page.edited_.references = static_cast<std::uint32_t>(index);
           });
    level(canvas);
    controls::note(canvas, "B-frames: none (frames go out in display order)");
    controls::note(canvas, "Low latency: on (a rare new picture leaves at once)");
  }

  // The levels offered for the codec and picture as edited: each codec's own (H.264's
  // 1080p60 level is 4.2, HEVC's 4.1), only those the picture fits.
  struct Levels {
    std::array<std::string_view, 4> names{};
    std::array<std::uint32_t, 4> ids{};
    std::size_t count = 0;
  };
  static Levels levels_offered(const PictureFormat& format) {
    static constexpr std::array<std::string_view, 3> kHevcNames{"4.1", "5.1", "5.2"};
    static constexpr std::array<std::uint32_t, 3> kHevcIds{123, 153, 156};
    static constexpr std::array<std::string_view, 3> kH264Names{"4.2", "5.1", "5.2"};
    static constexpr std::array<std::uint32_t, 3> kH264Ids{42, 51, 52};
    const std::uint32_t lowest =
        video::level_of(format.hevc, format.width, format.height, format.frames_per_second).idc;
    Levels offered;
    offered.names.at(0) = "Auto";
    offered.count = 1;
    for (std::size_t at = 0; at < kHevcIds.size(); ++at) {
      const std::uint32_t id = format.hevc ? kHevcIds.at(at) : kH264Ids.at(at);
      if (id >= lowest) {
        offered.names.at(offered.count) = format.hevc ? kHevcNames.at(at) : kH264Names.at(at);
        offered.ids.at(offered.count) = id;
        ++offered.count;
      }
    }
    return offered;
  }

  // The level the stream is told - Auto, or one of the codec's that the picture fits -
  // with its profile and the bitrate it is held to, worked out from the settings as
  // edited; and what Auto tells a device known to take more (core/cast/device_levels.h).
  void level(Canvas& canvas) {
    const Levels offered = levels_offered(edited_);
    // (A level kept that the picture no longer fits is the lowest that does: as Auto.)
    const std::span<const std::uint32_t> ids = std::span(offered.ids).first(offered.count);
    const auto found = static_cast<std::size_t>(std::ranges::find(ids, edited_.level) - ids.begin());
    choice(canvas, "Level", std::span(offered.names).first(offered.count), found < offered.count ? found : 0,
           [](CodecContent& page, std::size_t index) {
             page.edited_.level = levels_offered(page.edited_).ids.at(index);
           });
    const bool hevc = edited_.hevc;
    const video::LevelLimit& lowest =
        video::level_of(hevc, edited_.width, edited_.height, edited_.frames_per_second);
    const video::LevelLimit& told =
        video::level_for(hevc, edited_.width, edited_.height, edited_.frames_per_second, edited_.level);
    const video::LevelName name = video::level_name(hevc, told.idc);
    std::string_view profile = "High";
    if (hevc) {
      profile = edited_.ten_bit ? "Main10" : "Main";
    }
    controls::note(canvas, say("{} {} {}.{}{}", hevc ? "HEVC" : "H.264", profile, name.major, name.minor,
                               told.idc == lowest.idc ? ", the lowest that fits" : ""));
    constexpr std::uint32_t kKbpsPerMbps = 1000;
    const std::uint32_t ceiling =
        video::ceiling_kbps(hevc, edited_.width, edited_.height, edited_.frames_per_second, edited_.level);
    if (ceiling == video::kMostStreamKbps) {
      controls::note(canvas, say("Held to {} Mbit/s, the most a Cast device took", ceiling / kKbpsPerMbps));
    } else {
      controls::note(canvas, say("Held to {} Mbit/s, four fifths of the level's {}", ceiling / kKbpsPerMbps,
                                 told.kbps / kKbpsPerMbps));
    }
    // A device known to take more, or less: what it gets instead.
    for (const cast::DeviceLevels& device : cast::kKnownDevices) {
      const std::uint32_t level = cast::level_to_tell(hevc, device.model, edited_.level);
      const video::LevelLimit& its =
          video::level_for(hevc, edited_.width, edited_.height, edited_.frames_per_second, level);
      const std::uint32_t its_ceiling = cast::device_ceiling_kbps(
          hevc, device.model, edited_.width, edited_.height, edited_.frames_per_second, level);
      if (its.idc == told.idc && its_ceiling == ceiling) {
        continue;
      }
      const video::LevelName named = video::level_name(hevc, its.idc);
      controls::note(canvas, say("On a {}: {}.{}, held to {}", device.model, named.major, named.minor,
                                 its_ceiling / kKbpsPerMbps));
    }
  }

  // What the encoder of the last picture was asked for, and what it took.
  void taken(Canvas& canvas) {
    const VideoStatus& status = status_;
    canvas.heading("This PC's encoder (last picture)");
    if (status.encoder.empty()) {
      canvas.text("No picture yet", true);
      return;
    }
    canvas.text(say("{}{}{}", status.encoder, status.hardware ? ", hardware" : ", software",
                    status.gpu ? ", pictures as textures" : ""));
    for (const video::SettingNote& note : status.settings_taken) {
      Line line("{}: {}", note.name, note.wanted);
      if (!note.accepted) {
        line.add(", refused");
      } else if (note.now && *note.now != note.wanted) {
        line.append(", taken as {}", *note.now);
      } else {
        line.add(", taken");
      }
      canvas.text(line, true);
    }
  }

  std::vector<Hit> hits_;
  VideoStatus status_;  // the last picture's, kept from one painting to the next (its room reused)
  PictureFormat kept_;
  PictureFormat edited_;
  settings::SoundFormat sound_kept_;
  SoundNow sound_now_;  // (the live row's, its note's room kept)
  settings::SoundFormat sound_edited_;
  bool send_kept_ = false;  // the Video row: a picture is sent (video_settings::send_picture)
  bool send_edited_ = false;
  bool hevc_here_ = false;  // this PC can encode HEVC
  bool rows_on_ = true;     // the rows being drawn are in use (the picture's: Video not Off)
};

class CodecPage : public preferences_page_v3 {
 public:
  const char* get_name() override { return "Codec"; }
  GUID get_guid() override { return pages::kCodecPage; }
  GUID get_parent_guid() override { return pages::kChromecastPage; }
  preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent,
                                             preferences_page_callback::ptr callback) override {
    return fb2k::service_new<LivePageInstance>(parent, std::make_shared<CodecContent>(), std::move(callback),
                                               get_name());
  }
};

preferences_page_factory_t<CodecPage> g_codec_page;

}  // namespace
}  // namespace foc
