// The cast's own figures drawn over its picture, in the visualizer's top right corner (a test aid,
// unlisted: video.stats_osd 1): the sound's level, rate, bits and noise margin, its rate a second
// for the last 30 s coloured by level, the picture's codec, rate and quantizer, the visualizer's new
// pictures and drawing time, and foobar2000's processor and memory as the Resources page reads them -
// what the TV plays, on the TV, so that a test can be watched without the pages. The sound's figures are
// the stream's newest second: the pictures are made as its sound is written, so a picture and the
// figures drawn on it play together.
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
#include <string_view>

#include "component/status.h"
#include "component/video/compose/cast_composer.h"

namespace foc::video {

class StatsOsd final : public CastComposer::Overlay {
 public:
  // The picture's figures, the last second's.
  struct Picture {
    bool hevc = false;
    bool ten_bit = false;
    bool hardware = false;
    std::uint32_t height = 0;
    std::uint32_t frames_per_second = 0;
    std::uint32_t kbps = 0;              // as encoded
    std::uint32_t quantiser_tenths = 0;  // mean; 0: not reported
    std::uint32_t stride = 1;            // one new frame in so many (paced)
    // The visualizer: new pictures the device was shown, of those wanted a second; its drawing and the
    // encoder's time a picture (mean, microseconds); the size it draws at, in eighths of its place.
    std::uint32_t new_pictures = 0;
    std::uint32_t wanted = 0;
    std::uint32_t draw_us = 0;
    std::uint32_t encode_us = 0;
    std::uint32_t draw_eighths = 8;
  };

  StatsOsd() = default;
  ~StatsOsd() override = default;
  StatsOsd(const StatsOsd&) = delete;
  StatsOsd& operator=(const StatsOsd&) = delete;
  StatsOsd(StatsOsd&&) = delete;
  StatsOsd& operator=(StatsOsd&&) = delete;

  // Once a second: the figures to show (changed() if they look different).
  void set_figures(const SoundNow& sound, const Picture& picture);

  [[nodiscard]] bool changed() noexcept override { return changed_; }
  void paint(ID2D1DeviceContext& context, D2D1_RECT_F area, bool picture) override;

 private:
  static constexpr std::size_t kLineRoom = 96;
  struct Line {
    std::array<wchar_t, kLineRoom> words{};
    std::size_t length = 0;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    [[nodiscard]] std::wstring_view text() const noexcept { return {words.data(), length}; }
  };
  // `made` (of kLineRoom at most) into `line` if it differs; changed_ then.
  void take(Line& line, const std::array<wchar_t, kLineRoom>& made, std::size_t length);
  void take_sound(const SoundNow& sound);  // its two lines
  void take_picture(const Picture& picture);
  void take_visualiser(const Picture& picture);
  void take_resources();  // the process's, since the last time
  [[nodiscard]] bool prepare(ID2D1DeviceContext& context);
  void say(ID2D1DeviceContext& context, Line& line, IDWriteTextFormat& format, D2D1_RECT_F place,
           std::uint32_t colour);
  void graph(ID2D1DeviceContext& context, D2D1_RECT_F place);

  Line sound_;    // "Level 4 · 432 kbit/s"
  Line bits_;     // "7.7 bits (24–16) · 30 dB margin"
  Line picture_;  // "H.264, hardware · 1080p30 · 8.0 Mbit/s · QP 11"
  Line visual_;   // "Visualizer 30 of 30 new · draws 2.1 ms · encode 1.4 ms"
  Line machine_;  // "CPU 12% · ours 8% · 412 MB" (of one processor, as the Resources page)
  Line top_;      // the graph's top: the stream's rate uncompressed
  std::array<SoundSecond, SoundNow::kSeconds> seconds_{};
  std::uint32_t seconds_known_ = 0;
  std::uint32_t pcm_kbps_ = 0;
  // take_resources(): the process's and our threads' processor time (100 ns) when last read, and when.
  std::uint64_t process_ticks_ = 0;
  std::uint64_t own_ticks_ = 0;
  std::uint64_t read_at_ = 0;  // GetTickCount64, ms
  Microsoft::WRL::ComPtr<IDWriteFactory> text_factory_;
  Microsoft::WRL::ComPtr<IDWriteTextFormat> format_;
  Microsoft::WRL::ComPtr<IDWriteTextFormat> small_;
  Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
  bool changed_ = true;
};

}  // namespace foc::video
