// The cast's own figures drawn over its picture, along the top of the visualizer's place (a test aid,
// unlisted: video.stats_osd 1) - what the TV plays, on the TV, so that a test can be watched without the
// pages. Three columns, as many as fit, from the left:
// - Audio: the stream's format; the shed's level, its blocks and how high it reads under a master's cut;
//   the rate, of the rate uncompressed; the bits used and how far under the music the shed's noise
//   stays; the rate a second for the last 30 s, coloured by level, marked along its top where the shed
//   read lower.
// - Video: codec, encoder, size; the rate control, effort, reference frames and keyframe spacing; the
//   rate, its peak and the ceiling; the quantizer (mean and range this second, the rate guard's when it
//   takes over) and the frames since a keyframe; the rate and quantizer a second for the last 30 s.
// - A line each: the TV's buffer and the picture's lead; delivery and the link; the visualizer; each
//   stage's time a frame; the pace; the processor; memory.
// Dense on purpose: it is read on a television. Each figure that changes keeps its room (OsdSlot), so
// the words after it stay put and the picture under them still: less to see move, less to encode. The sound's
// figures are the stream's newest second: the pictures are made as its sound is written, so a picture and the
// figures drawn on it play together.
//
// On one panel (85% opaque), or per line: an opaque ground under each line, graph and key only (the user's
// taste for text over a picture; as few bits, measured 2026-12-27: the grounds hide the visualizer's motion).
//
// Drawn by Direct2D in the visualizer's place (CastComposer::Overlay): the conversion then does not
// set the visualizer in (VideoPipeline), each new picture of it is drawn. On the picture thread;
// nothing allocated per picture - a line is laid out again only when its words change (once a
// second at most).
#pragma once

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "component/status.h"
#include "component/video/compose/cast_composer.h"
#include "core/video/encode/encoder_catalog.h"
#include "core/video/stats/video_stats.h"

namespace foc::video {

// A part of an OSD line in a colour of its own (the rest of the line dim): a figure, a section's name.
struct OsdSpan {
  std::uint16_t from = 0;
  std::uint8_t length = 0;
  std::uint8_t strong = 0;  // a section's name: bold and smaller
  std::uint32_t colour = 0;
  friend bool operator==(const OsdSpan&, const OsdSpan&) = default;
};

// An OSD line's words and its coloured parts (made afresh each time: what lies past them stays zero).
struct OsdWords {
  static constexpr std::size_t kRoom = 112;
  static constexpr std::size_t kSpans = 14;
  std::array<wchar_t, kRoom> text{};
  std::array<OsdSpan, kSpans> spans{};
  std::uint32_t length = 0;
  std::uint32_t span_count = 0;
  friend bool operator==(const OsdWords&, const OsdWords&) = default;
};

// A changing figure's room, in characters: it grows at once to a wider figure and comes back down only
// after 30 s of narrower ones. A figure is padded to it with figure spaces, as wide as a digit.
struct OsdSlot {
  std::uint8_t width = 0;
  std::uint8_t narrower_for = 0;  // seconds (the figures come once a second)
};
inline constexpr std::size_t kOsdSlots = 44;
using OsdSlots = std::array<OsdSlot, kOsdSlots>;

class StatsOsd final : public CastComposer::Overlay {
 public:
  // The picture's figures, the last second's.
  struct Picture {
    std::string_view encoder;          // its name (UTF-8)
    std::string_view visualiser;       // the visualizer's name (UTF-8)
    std::uint64_t since_keyframe = 0;  // frames
    std::uint32_t height = 0;
    std::uint32_t frames_per_second = 0;
    // As set: the rate (or the quality, 0-100), the effort (0-100), the reference frames (0: the
    // encoder's choice) and what the encoder read back (0: it did not say), the keyframe spacing; the
    // most the stream may carry; the rate guard's quantizer for predicted frames (0: the encoder's own).
    std::uint32_t target_kbps = 0;
    std::uint32_t quality = 0;
    std::uint32_t effort = 0;
    std::uint32_t references = 0;
    std::uint32_t references_now = 0;
    std::uint32_t keyframe_seconds = 0;
    std::uint32_t ceiling_kbps = 0;
    std::uint32_t guard_quantiser = 0;
    // The visualizer: the size drawn, the new pictures the device was shown of those wanted a second,
    // the longest stretch without one (ms).
    std::uint32_t drawn_width = 0;
    std::uint32_t drawn_height = 0;
    std::uint32_t new_pictures = 0;
    std::uint32_t wanted = 0;
    std::uint32_t still_ms = 0;
    // Each stage's mean a frame (microseconds): the visualizer's drawing, taking its picture, the
    // layout, the conversion, the encoder.
    std::uint32_t draw_us = 0;
    std::uint32_t take_us = 0;
    std::uint32_t layout_us = 0;
    std::uint32_t convert_us = 0;
    std::uint32_t encode_us = 0;
    // The pace: one frame in `stride` gets a new picture; the encoder's pictures a second while they
    // wait for it (0: it keeps up); frames held late, for weight or passed by the clock; the sound's
    // wait for the picture (ms); how far ahead of the device's need the picture was made (ms); what
    // the link carried of what the stream needs (%, 0: not measured).
    std::uint32_t stride = 1;
    std::uint32_t encoder_pace = 0;
    std::uint32_t held = 0;
    std::uint32_t waited_ms = 0;
    std::int32_t ahead_ms = 0;
    std::uint32_t link_percent = 0;
    video::RateControl rate_control = video::RateControl::ConstantBitrate;
    bool hevc = false;
    bool ten_bit = false;
    bool hardware = false;
    bool playing = false;        // the device plays (ahead_ms is known)
    bool visual_whole = false;   // the visualizer fills the picture, the layout over it
    bool link_stride = false;    // the link set the stride, not the encoder
    bool guard_holding = false;  // the rate guard holds every other picture
  };

  explicit StatsOsd(bool per_line);
  ~StatsOsd() override = default;
  StatsOsd(const StatsOsd&) = delete;
  StatsOsd& operator=(const StatsOsd&) = delete;
  StatsOsd(StatsOsd&&) = delete;
  StatsOsd& operator=(StatsOsd&&) = delete;

  // Once a second: the figures to show (changed() if they look different).
  void set_figures(const SoundNow& sound, const DeliveryNow& delivery, const Picture& picture,
                   const VideoStats& stats);

  [[nodiscard]] bool changed() noexcept override { return changed_; }
  void paint(ID2D1DeviceContext& context, D2D1_RECT_F area, bool picture) override;

 private:
  static constexpr std::size_t kSeconds = SoundNow::kSeconds;  // the graphs'
  static constexpr std::size_t kColumnLines = 4;               // the audio's and the video's
  static constexpr std::size_t kRestLines = 7;
  static constexpr std::size_t kBrushes = 16;
  struct Line {
    OsdWords words;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    DWRITE_TEXT_METRICS metrics{};  // the layout's, as it was made
  };
  struct Brush {
    std::uint32_t colour = 0;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
  };
  // `made` into `line` if it differs; changed_ then.
  void take(Line& line, const OsdWords& made);
  void take_sound(const SoundNow& sound, const DeliveryNow& delivery);
  void take_picture(const Picture& picture, const VideoStats& stats);
  void take_graphs(const SoundNow& sound, const Picture& picture, const VideoStats& stats);
  void take_delivery(const DeliveryNow& delivery, const Picture& picture);
  void take_frames(const Picture& picture);  // the visualizer, the stages, the pace
  void take_resources();                     // the process's, since the last time
  [[nodiscard]] bool prepare(ID2D1DeviceContext& context);
  [[nodiscard]] ID2D1SolidColorBrush* brush(ID2D1DeviceContext& context, std::uint32_t colour);
  void say(ID2D1DeviceContext& context, Line& line, IDWriteTextFormat& format, D2D1_RECT_F place);
  // Per line: a line's ground, from where its words start to where they end.
  void ground(ID2D1DeviceContext& context, const Line& line, D2D1_RECT_F place);
  void ground(ID2D1DeviceContext& context, D2D1_RECT_F behind);
  void sound_graph(ID2D1DeviceContext& context, D2D1_RECT_F place);
  void picture_graph(ID2D1DeviceContext& context, D2D1_RECT_F place);
  void frame_graph(ID2D1DeviceContext& context, D2D1_RECT_F place);  // its top and bottom lines
  // A column of lines from `place`'s top; with a graph and its key under them (the sound's or the
  // picture's).
  void column(ID2D1DeviceContext& context, std::span<Line> lines, D2D1_RECT_F place);
  void graph_column(ID2D1DeviceContext& context, std::span<Line> lines, D2D1_RECT_F place, bool sound);

  std::array<Line, kColumnLines> audio_;
  std::array<Line, kColumnLines> video_;
  std::array<Line, kRestLines> rest_;
  Line audio_top_;  // the graphs' tops: the sound's rate uncompressed, the picture's scale (Mbit/s)
  Line video_top_;
  Line audio_key_;  // the graphs' keys
  Line video_key_;
  OsdSlots slots_{};
  std::array<SoundSecond, kSeconds> seconds_{};
  std::uint32_t seconds_known_ = 0;
  std::uint32_t pcm_kbps_ = 0;
  std::uint32_t ceiling_hundreds_ = 0;  // the shed's top without a cut, in 100 Hz (the graph's marks)
  std::array<std::uint32_t, kSeconds> video_kbps_{};  // the oldest first
  std::array<std::uint32_t, kSeconds> video_quantiser_{};
  std::uint32_t video_scale_kbps_ = 1;  // the picture graph's top
  std::uint32_t video_target_kbps_ = 0;
  // take_resources(): the process's and our threads' processor time (100 ns) when last read, our
  // allocations, and when.
  std::uint64_t process_ticks_ = 0;
  std::uint64_t own_ticks_ = 0;
  std::uint64_t allocations_ = 0;
  std::uint64_t read_at_ = 0;  // GetTickCount64, ms
  Microsoft::WRL::ComPtr<IDWriteFactory> text_factory_;
  Microsoft::WRL::ComPtr<IDWriteTextFormat> format_;
  Microsoft::WRL::ComPtr<IDWriteTextFormat> small_;
  Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> paint_;  // the ground and the graphs (its colour changes)
  std::array<Brush, kBrushes> brushes_{};               // the words' (each keeps its colour)
  std::size_t brush_count_ = 0;
  bool per_line_ = false;
  bool changed_ = true;
};

}  // namespace foc::video
