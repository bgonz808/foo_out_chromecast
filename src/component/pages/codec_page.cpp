// Playback > Output > Chromecast > Codec: the cast picture's format and how the encoder
// spends its bits. Painted like the other pages (controls.h); edits wait for Apply, and
// a picture already running keeps its settings until its next stream.
#include <SDK/foobar2000.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "charts.h"
#include "component/settings.h"
#include "component/video/video_board.h"
#include "component/video/video_settings.h"
#include "controls.h"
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

class CodecContent final : public PageContent {
 public:
  CodecContent() : kept_(settings::picture_format()), edited_(kept_) {}

  int draw(HDC dc, const RECT& area) override {
    const Theme theme = current_theme();
    fill(dc, area, theme.background);
    HGDIOBJ old_font = SelectObject(dc, theme.font);
    Canvas canvas(dc, area, theme);
    hits_.clear();
    picture(canvas);
    bits(canvas);
    encoder(canvas);
    canvas.text("Apply restarts a playing cast where it is: a moment of silence.", true);
    taken(canvas);
    SelectObject(dc, old_font);
    return canvas.height(area);
  }

  bool click(POINT where) override {
    for (const Hit& hit : hits_) {
      if (PtInRect(&hit.place, where) != FALSE && hit.on_click) {
        hit.on_click();
        return true;
      }
    }
    return false;
  }

  bool wheel(POINT where, int notches) override {
    for (const Hit& hit : hits_) {
      if (PtInRect(&hit.row, where) != FALSE && hit.on_wheel && notches != 0) {
        hit.on_wheel(notches);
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
    if (!(edited_ == kept_)) {
      flags |= static_cast<t_uint32>(preferences_state::changed);
    }
    return flags;
  }

  void apply() override {
    const bool changed = !(kept_ == edited_);
    settings::save_picture_format(edited_);
    kept_ = edited_;
    // A running stream cannot take these over (the encoder is set up once): it is
    // started again where it is, at once, instead of at the user's next seek.
    if (changed && video_settings::send_picture()) {
      restart_stream_in_place();
    }
  }

  void restore_defaults() override { edited_ = settings::default_picture_format(); }

 private:
  // A place that answers: a click there, and the wheel anywhere on its row.
  struct Hit {
    RECT place{};
    RECT row{};
    std::function<void()> on_click;
    std::function<void(int)> on_wheel;
  };

  // A row of choices: a click picks one; the wheel moves along them.
  void choice(Canvas& canvas, std::string_view name, std::span<const std::string_view> options,
              std::size_t chosen, const std::function<void(std::size_t)>& pick, bool enabled = true) {
    const std::vector<RECT> places = controls::choices(canvas, name, options, chosen, enabled);
    if (!enabled || places.empty()) {
      return;
    }
    const RECT row{canvas.left(), places.front().top, places.back().right, places.front().bottom};
    for (std::size_t index = 0; index < places.size(); ++index) {
      hits_.push_back(Hit{
          .place = places[index],
          .row = row,
          .on_click = [pick, index] { pick(index); },
          .on_wheel =
              [pick, chosen, count = places.size()](int notches) {
                const auto from = static_cast<int>(std::min(chosen, count - 1));
                pick(static_cast<std::size_t>(std::clamp(from - notches, 0, static_cast<int>(count) - 1)));
              }});
    }
  }

  void toggle(Canvas& canvas, std::string_view name, std::string_view text, bool& value) {
    const RECT place = controls::toggle(canvas, name, text, value);
    hits_.push_back(
        Hit{.place = place, .row = place, .on_click = [&value] { value = !value; }, .on_wheel = {}});
  }

  // A value with steps: a click on - or +, or the wheel over the row.
  void stepper(Canvas& canvas, std::string_view name, std::string_view value, bool enabled,
               const std::function<void(int)>& step) {
    const std::array<RECT, 3> places = controls::stepper(canvas, name, value, enabled);
    if (!enabled) {
      return;
    }
    const RECT row{canvas.left(), places[0].top, places[2].right, places[0].bottom};
    hits_.push_back(Hit{.place = places[0], .row = row, .on_click = [step] { step(-1); }, .on_wheel = step});
    hits_.push_back(Hit{.place = places[2], .row = row, .on_click = [step] { step(1); }, .on_wheel = step});
  }

  void picture(Canvas& canvas) {
    constexpr std::array<std::string_view, 2> kCodecs{"H.264", "HEVC"};
    constexpr std::array<std::string_view, 4> kSizes{"720p", "1080p", "1440p", "2160p"};
    constexpr std::array<std::string_view, 5> kRates{"24", "25", "30", "50", "60"};
    canvas.heading("Picture");
    choice(canvas, "Codec", kCodecs, edited_.hevc ? 1 : 0,
           [this](std::size_t index) { edited_.hevc = index == 1; });
    controls::note(canvas, edited_.hevc ? "Chromecast Ultra, with Google TV, TVs with Cast built in"
                                        : "Every Chromecast");
    choice(canvas, "Size", kSizes, index_of(settings::kPictureHeights, edited_.height),
           [this](std::size_t index) {
             edited_.height = settings::kPictureHeights.at(index);
             edited_.width = settings::width_for(edited_.height);
           });
    if (!edited_.hevc && edited_.height > kH264Tallest) {
      controls::note(canvas, "H.264 above 1080p is past most Chromecasts' decoders: use HEVC");
    }
    choice(canvas, "Frames a second", kRates, index_of(settings::kPictureRates, edited_.frames_per_second),
           [this](std::size_t index) { edited_.frames_per_second = settings::kPictureRates.at(index); });
    toggle(canvas, "Layout", "Cover, text and progress", edited_.layout);
    toggle(canvas, "Zero copy", "Keep pictures on the graphics card", edited_.zero_copy);
  }

  void bits(Canvas& canvas) {
    constexpr std::array<std::string_view, 3> kRateControls{"Constant bitrate", "Variable bitrate",
                                                            "Quality"};
    canvas.heading("Bits");
    choice(canvas, "Rate control", kRateControls, static_cast<std::size_t>(edited_.rate),
           [this](std::size_t index) { edited_.rate = static_cast<PictureRate>(index); });
    const bool by_quality = edited_.rate == PictureRate::Quality;
    stepper(canvas, "Bitrate", std::format("{} kbit/s", edited_.kbps), !by_quality,
            [this](int direction) { edited_.kbps = step_along(kBitrates, edited_.kbps, direction); });
    if (edited_.rate == PictureRate::Variable) {
      controls::note(canvas, std::format("on average; up to {} kbit/s", edited_.kbps * 2));
    }
    stepper(canvas, "Quality", std::format("{}", edited_.quality), by_quality, [this](int direction) {
      const auto moved =
          static_cast<std::int64_t>(edited_.quality) + (direction * std::int64_t{kQualityStep});
      edited_.quality = static_cast<std::uint32_t>(
          std::clamp<std::int64_t>(moved, settings::kLeastQuality, settings::kMostQuality));
    });
    if (by_quality) {
      controls::note(canvas, "1-100, higher is better; the bitrate follows the picture");
    }
  }

  void encoder(Canvas& canvas) {
    constexpr std::array<std::string_view, 3> kSpeeds{"Faster", "Balanced", "Better"};
    constexpr std::array<std::string_view, 4> kKeyframes{"1 s", "2 s", "4 s", "8 s"};
    constexpr std::array<std::string_view, 5> kReferences{"Auto", "1", "2", "3", "4"};
    canvas.heading("Encoder");
    choice(canvas, "Speed", kSpeeds, static_cast<std::size_t>(edited_.speed),
           [this](std::size_t index) { edited_.speed = static_cast<PictureSpeed>(index); });
    choice(canvas, "Keyframe every", kKeyframes,
           index_of(settings::kKeyframeChoices, edited_.keyframe_seconds),
           [this](std::size_t index) { edited_.keyframe_seconds = settings::kKeyframeChoices.at(index); });
    choice(canvas, "References", kReferences, std::min<std::size_t>(edited_.references, kReferences.size()),
           [this](std::size_t index) { edited_.references = static_cast<std::uint32_t>(index); });
    controls::note(canvas, "B-frames: none (frames go out in display order)");
    controls::note(canvas, "Low latency: on (a rare new picture leaves at once)");
  }

  // What the encoder of the last picture was asked for, and what it took.
  static void taken(Canvas& canvas) {
    const VideoStatus status = VideoBoard::instance().snapshot();
    canvas.heading("This PC's encoder (last picture)");
    if (status.encoder.empty()) {
      canvas.text("No picture yet", true);
      return;
    }
    canvas.text(std::format("{}{}{}", status.encoder, status.hardware ? ", hardware" : ", software",
                            status.gpu ? ", pictures as textures" : ""));
    for (const video::SettingNote& note : status.settings_taken) {
      std::string line = std::format("{}: {}", note.name, note.wanted);
      if (!note.accepted) {
        line += ", refused";
      } else if (note.now && *note.now != note.wanted) {
        line += std::format(", taken as {}", *note.now);
      } else {
        line += ", taken";
      }
      canvas.text(line, true);
    }
  }

  std::vector<Hit> hits_;
  PictureFormat kept_;
  PictureFormat edited_;
};

class CodecPage : public preferences_page_v3 {
 public:
  const char* get_name() override { return "Codec"; }
  GUID get_guid() override { return pages::kCodecPage; }
  GUID get_parent_guid() override { return pages::kChromecastPage; }
  preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent,
                                             preferences_page_callback::ptr callback) override {
    return fb2k::service_new<LivePageInstance>(parent, std::make_shared<CodecContent>(), std::move(callback));
  }
};

preferences_page_factory_t<CodecPage> g_codec_page;

}  // namespace
}  // namespace foc
