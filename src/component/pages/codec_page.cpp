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
    audio(canvas);
    picture(canvas);  // (its Video row Off: the picture's rows out of use from there)
    bits(canvas);
    encoder(canvas);
    rows_on_ = true;
    canvas.text("Apply restarts a playing cast where it is: a moment of silence.", true);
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
    // The sound's format and the send switch come with a stream: it is started again where it is.
    // The picture's settings: a playing cast does the least that works (settings_scope.h; most of
    // this page's need a new stream, as the encoder is set up once).
    if (sound_changed || send_changed) {
      restart_stream_in_place();
    } else if (picture_changed && send_edited_) {
      picture_settings_changed();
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
    constexpr std::array<std::string_view, settings::kShedTops.size()> kTops{"16k", "14k", "12k"};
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
    {
      controls::Pair pair(canvas, canvas.line() * kSecondLabelLines);
      stepper(canvas, "Deepest", say("Level {}", sound_edited_.shed_deepest), true,
              [](CodecContent& page, int direction) {
                const auto moved = static_cast<std::int64_t>(page.sound_edited_.shed_deepest) + direction;
                page.sound_edited_.shed_deepest = static_cast<std::uint32_t>(
                    std::clamp<std::int64_t>(moved, 1, sound::AdaptiveShed::kLevels));
              });
      pair.second();
      choice(canvas, "Analysis", kTops, index_of(settings::kShedTops, sound_edited_.shed_top_hz),
             [](CodecContent& page, std::size_t index) {
               page.sound_edited_.shed_top_hz = settings::kShedTops.at(index);
             });
    }
    controls::note(canvas, "1 finest to 7 smallest; 4 is about 500 kbit/s");
    if (sound_edited_.shed_top_hz != settings::kShedTops.front()) {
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
    canvas.advance(canvas.line() / 2);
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
    const Line how = sound_now_.level == 0 ? Line("Lossless") : Line("Shed, level {}", sound_now_.level);
    // (The block's frames only when they change: with variable blocks.)
    const WideLine words(sound_now_.variable_blocks ? say("{} · {} kbit/s · {} · blocks of {}", how,
                                                          sound_now_.kbps, kept, sound_now_.block)
                                                    : say("{} · {} kbit/s · {}", how, sound_now_.kbps, kept));
    const WideLine name("Audio");
    const RECT label{canvas.left(), canvas.top(), canvas.left() + canvas.labels(),
                     canvas.top() + canvas.line()};
    SetTextColor(canvas.dc(), canvas.theme().dim);
    draw_line(canvas.dc(), name.data(), name.size(), label, DT_SINGLELINE | DT_NOPREFIX);
    const RECT place{label.right, label.top, canvas.right(), label.bottom};
    SetTextColor(canvas.dc(), canvas.theme().text);
    draw_line(canvas.dc(), words.data(), words.size(), place, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    canvas.advance(canvas.line() + controls::kGap);
    bit_bar(canvas);
    strips(canvas);
  }

  static constexpr std::uint32_t kTenths = 10;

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
    constexpr int kEighths = 8;
    const int pitch = std::max((canvas.line() * 3) / kEighths, 3);  // a cell and a pixel of air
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
    int along = left + (bits * pitch) + gap;
    const int lsb = static_cast<int>(controls::text_size(dc, L"0b LSB").cx);
    small_print(canvas, "0b LSB", RECT{along, top, along + lsb, top + tall}, DT_LEFT | DT_VCENTER);
    along += lsb + (canvas.line() / 2);
    // (Unused bits are the track's grey, as nothing is on the other pages' charts: not keyed.)
    const std::array<std::pair<std::string_view, COLORREF>, 2> key{
        {{"kept", colours.kept}, {"shed", colours.shed}}};
    const int square = tall / 2;
    for (const auto& [name, colour] : key) {
      const int width = square + gap + static_cast<int>(controls::text_size(dc, WideLine(name).view()).cx);
      if (along + width > canvas.right()) {
        break;
      }
      const int middle = top + (tall / 2);
      fill(dc, RECT{along, middle - (square / 2), along + square, middle - (square / 2) + square}, colour);
      small_print(canvas, name, RECT{along + square + gap, top, along + width, top + tall},
                  DT_LEFT | DT_VCENTER);
      along += width + (canvas.line() / 2);
    }
    SelectObject(dc, normal);
    canvas.advance(tall + controls::kGap);
  }

  // The last 30 s, a column a second, oldest left: the bits (top bit at the top: unused, kept,
  // shed, unused), then the rate (from nothing up to the stream's rate uncompressed), each with
  // its axis.
  void strips(Canvas& canvas) {
    const int tall = 2 * canvas.line();
    if (!canvas.shown(tall)) {
      canvas.advance(tall + controls::kGap);
      return;
    }
    HDC dc = canvas.dc();
    HGDIOBJ normal = SelectObject(dc, canvas.small_font());
    SetTextColor(dc, canvas.theme().dim);
    const BitColours colours = bit_colours(canvas);
    const int top = canvas.top();
    const int bottom = top + tall;
    const int line = canvas.small_line();
    const int left = canvas.left() + canvas.labels();
    const int gap = canvas.line() / 4;
    const Line top_rate = sound_now_.pcm_kbps >= kThousand ? say("{},{:03}", sound_now_.pcm_kbps / kThousand,
                                                                 sound_now_.pcm_kbps % kThousand)
                                                           : say("{}", sound_now_.pcm_kbps);
    const int axis =
        static_cast<int>(controls::text_size(dc, WideLine(top_rate.view()).view()).cx) + (2 * gap);
    const int unit = static_cast<int>(controls::text_size(dc, L"kbit/s").cx) + gap;
    const int strip = std::max((canvas.right() - left - axis - unit - canvas.line()) / 2, 0);
    const auto seconds = static_cast<int>(SoundNow::kSeconds);
    const int pitch = std::max(strip / seconds, 1);
    const int width = pitch;  // (edge to edge, as the other pages' charts)
    const int known = static_cast<int>(sound_now_.seconds_known);
    const auto bits = static_cast<double>(sound_now_.bits) * kTenths;
    const auto down = [top, tall](double share) {
      return top + static_cast<int>(std::lround(tall * std::clamp(share, 0.0, 1.0)));
    };

    small_print(canvas, say("MSB {}b", sound_now_.bits).view(),
                RECT{canvas.left(), top, left - gap, top + line}, DT_RIGHT | DT_TOP);
    small_print(canvas, "LSB 0b", RECT{canvas.left(), bottom - line, left - gap, bottom},
                DT_RIGHT | DT_BOTTOM);
    const int rate_left = left + (seconds * pitch) + axis + canvas.line();
    small_print(canvas, top_rate.view(), RECT{rate_left - axis, top, rate_left - gap, top + line},
                DT_RIGHT | DT_TOP);
    small_print(canvas, "0", RECT{rate_left - axis, bottom - line, rate_left - gap, bottom},
                DT_RIGHT | DT_BOTTOM);
    const int rate_right = rate_left + (seconds * pitch);
    small_print(canvas, "kbit/s", RECT{rate_right + gap, bottom - line, rate_right + unit, bottom},
                DT_LEFT | DT_BOTTOM);

    for (int index = 0; index < seconds; ++index) {
      const SoundSecond& second = sound_now_.seconds.at(static_cast<std::size_t>(index));
      const bool is_known = index >= seconds - known;
      const RECT bits_column{left + (index * pitch), top, left + (index * pitch) + width, bottom};
      fill(dc, bits_column, colours.unused);
      if (is_known && second.kept_tenths != 0) {
        const double had = std::max(second.source_tenths, second.kept_tenths);
        const int kept_end = down(second.kept_tenths / bits);
        fill(dc, RECT{bits_column.left, kept_end, bits_column.right, down(had / bits)}, colours.shed);
        fill(dc, RECT{bits_column.left, down(second.headroom_tenths / bits), bits_column.right, kept_end},
             colours.kept);
      }
      const RECT rate_column{rate_left + (index * pitch), top, rate_left + (index * pitch) + width, bottom};
      fill(dc, rate_column, colours.unused);
      if (is_known && sound_now_.pcm_kbps != 0) {
        const double share = static_cast<double>(second.kbps) / sound_now_.pcm_kbps;
        fill(dc, RECT{rate_column.left, bottom - (down(share) - top), rate_column.right, bottom},
             colours.kept);
      }
    }
    SelectObject(dc, normal);
    canvas.advance(tall + controls::kGap);
  }

  static constexpr std::uint32_t kThousand = 1000;

  void picture(Canvas& canvas) {
    constexpr std::array<std::string_view, 4> kSizes{"720p", "1080p", "1440p", "2160p"};
    constexpr std::array<std::string_view, 5> kRates{"24", "25", "30", "50", "60"};
    canvas.heading("Picture");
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
  }

  void bits(Canvas& canvas) {
    constexpr std::array<std::string_view, 3> kRateControls{"Constant bitrate", "Variable bitrate",
                                                            "Quality"};
    canvas.heading("Bits");
    choice(
        canvas, "Rate control", kRateControls, static_cast<std::size_t>(edited_.rate),
        [](CodecContent& page, std::size_t index) { page.edited_.rate = static_cast<PictureRate>(index); });
    const bool by_quality = edited_.rate == PictureRate::Quality;
    stepper(canvas, "Bitrate", say("{} kbit/s", edited_.kbps), !by_quality,
            [](CodecContent& page, int direction) {
              page.edited_.kbps = step_along(kBitrates, page.edited_.kbps, direction);
            });
    if (edited_.rate == PictureRate::Variable) {
      controls::note(canvas, say("on average; up to {} kbit/s", edited_.kbps * 2));
    }
    stepper(canvas, "Quality", say("{}", edited_.quality), by_quality, [](CodecContent& page, int direction) {
      const auto moved =
          static_cast<std::int64_t>(page.edited_.quality) + (direction * std::int64_t{kQualityStep});
      page.edited_.quality = static_cast<std::uint32_t>(
          std::clamp<std::int64_t>(moved, settings::kLeastQuality, settings::kMostQuality));
    });
    if (by_quality) {
      controls::note(canvas, "1-100, higher is better; the bitrate follows the picture");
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
    VideoBoard::instance().snapshot(status_);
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
