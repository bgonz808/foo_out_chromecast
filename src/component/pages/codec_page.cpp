// Playback > Output > Chromecast > Codec: the cast picture's format and how the encoder
// spends its bits. Painted like the other pages (controls.h); edits wait for Apply, and
// a picture already running keeps its settings until its next stream.
#include <SDK/foobar2000.h>

#include <algorithm>
#include <array>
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
    constexpr std::array<std::string_view, 2> kDepths{"24 bits", "16 bits"};
    constexpr std::array<std::string_view, settings::kSampleRateChoices.size()> kRates{"Track", "44.1", "48",
                                                                                       "88.2", "96"};
    canvas.heading("Audio");
    choice(canvas, "Format", kFormats, sound_edited_.flac ? 0 : 1,
           [](CodecContent& page, std::size_t index) { page.sound_edited_.flac = index == 0; });
    controls::note(canvas, sound_edited_.flac ? "Lossless, a third fewer bytes than WAV"
                                              : "Lossless; with a picture, FLAC all the same");
    choice(canvas, "Depth", kDepths, sound_edited_.sixteen_bits ? 1 : 0,
           [](CodecContent& page, std::size_t index) { page.sound_edited_.sixteen_bits = index == 1; });
    if (sound_edited_.sixteen_bits) {
      controls::note(canvas, "For a device that cannot play 24");
    }
    const std::size_t rate = index_of(settings::kSampleRateChoices, sound_edited_.sample_rate);
    choice(canvas, "Rate (kHz)", kRates, rate, [](CodecContent& page, std::size_t index) {
      page.sound_edited_.sample_rate = settings::kSampleRateChoices.at(index);
    });
    if (rate == kRates.size()) {
      controls::note(canvas, say("Now {} Hz (set in Advanced before)", sound_edited_.sample_rate));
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

  // Audio rate shedding (FLAC): when, how deep and how; and the sound now, while a cast plays.
  void shedding(Canvas& canvas) {
    using settings::RateShed;
    constexpr std::array<std::string_view, 3> kModes{"Off", "Auto", "Force"};
    constexpr std::array<std::string_view, settings::kShedTops.size()> kTops{"16", "14", "12"};
    const RateShed mode = sound_edited_.rate_shed;
    choice(canvas, "Rate shedding", kModes, static_cast<std::size_t>(mode),
           [](CodecContent& page, std::size_t index) {
             page.sound_edited_.rate_shed = static_cast<RateShed>(index);
           });
    if (mode == RateShed::Off) {
      controls::note(canvas, "Lossless always");
    } else if (mode == RateShed::Auto) {
      controls::note(canvas, "Smaller only when the link falls short (to come: lossless for now)");
    } else {
      controls::note(canvas, "Always smaller, at Deepest: to try it");
    }
    const bool rows_were = rows_on_;
    rows_on_ = rows_were && mode != RateShed::Off;
    stepper(canvas, "Deepest", say("Level {}", sound_edited_.shed_deepest), true,
            [](CodecContent& page, int direction) {
              const auto moved = static_cast<std::int64_t>(page.sound_edited_.shed_deepest) + direction;
              page.sound_edited_.shed_deepest = static_cast<std::uint32_t>(
                  std::clamp<std::int64_t>(moved, 1, sound::AdaptiveShed::kLevels));
            });
    controls::note(canvas, "1 the finest, 7 the smallest; 4 about 500 kbit/s");
    toggle(canvas, "Shaped noise", "The noise follows the music", sound_edited_.shed_shaped);
    choice(canvas, "Top (kHz)", kTops, index_of(settings::kShedTops, sound_edited_.shed_top_hz),
           [](CodecContent& page, std::size_t index) {
             page.sound_edited_.shed_top_hz = settings::kShedTops.at(index);
           });
    if (sound_edited_.shed_top_hz != settings::kShedTops.front()) {
      controls::note(canvas, "Sheds more of dull sound; bright sound can suffer");
    }
    toggle(canvas, "Changing blocks", "Long blocks while lossless", sound_edited_.changing_blocks);
    if (sound_edited_.changing_blocks) {
      controls::note(canvas, "Fewer players take it. A track a stream, sound alone");
    }
    rows_on_ = rows_were;
    sound_now(canvas);
  }

  // The sound as the last second sent it: lossless or shed, its rate, the bits it kept.
  void sound_now(Canvas& canvas) {
    StatusBoard::instance().sound(sound_now_);
    if (!sound_now_.known) {
      return;
    }
    constexpr std::uint32_t kTenths = 10;
    const Line kept = sound_now_.kept_tenths == 0 ? Line("silence")
                                                  : Line("{}.{} of {} bits", sound_now_.kept_tenths / kTenths,
                                                         sound_now_.kept_tenths % kTenths, sound_now_.bits);
    const Line how = sound_now_.level == 0
                         ? Line("lossless")
                         : Line("shed, level {}{}", sound_now_.level, sound_now_.forced ? " (Force)" : "");
    controls::label(canvas, "Now", true);
    const WideLine words(
        say("{}   {} kbit/s   {}   {}-frame blocks", how, sound_now_.kbps, kept, sound_now_.block));
    SetTextColor(canvas.dc(), canvas.theme().text);
    const RECT place{canvas.left() + canvas.labels(), canvas.top(), canvas.right(),
                     canvas.top() + controls::row_height(canvas)};
    draw_line(canvas.dc(), words.data(), words.size(), place,
              DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    controls::end_row(canvas);
    if (!sound_now_.note.empty()) {
      controls::note(canvas, sound_now_.note);
    }
  }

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
