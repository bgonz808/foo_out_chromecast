// The picture for a cast, made as the sound is written: a visualiser (run as a
// private copy, see vis_host.h) is shown the sound, and its pictures are encoded
// into frames that follow the sound's head.
//
// The output hands over each stream's sound as it writes it; this turns that into
// one queue of encoded frames per stream, which the stream carries to the device
// (see PcmStream and AvMuxer). Frame n of a stream belongs at n / rate seconds of
// that stream's sound.
//
// Everything slow happens on the pipeline's own thread. The calls the output makes
// only hand data over and return.
//
// As it stands (first version):
//  - the visualiser runs in real time at the sound's head. While the device's buffer
//    is first filled - faster than real time - the frames repeat the latest picture;
//  - the picture is the visualiser alone, full size: no cover, text or progress yet;
//  - each picture passes through main memory and is converted on the processor.
#pragma once

#include <SDK/foobar2000.h>

#include "component/settings.h"
#include "core/video/codec.h"
#include "core/video/encode/encoder_catalog.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include "core/video/stream/video_frames.h"

namespace foc {

class VideoPipeline {
 public:
  // How a visualizer's size follows how it keeps up (core/video/host/draw_scale.h).
  enum class DrawAdapt : std::uint8_t {
    Off,       // its size kept (pegged)
    Eager,     // its FPS kept: the size gives way at once
    Reluctant  // its resolution kept: the size gives way only far behind, for long
  };

  struct Setup {
    GUID visualiser{};
    std::uint32_t width = 0;  // both even
    std::uint32_t height = 0;
    std::uint32_t frames_per_second = 0;
    std::uint32_t kbps = 0;
    // A test aid: each second's figures also go to %TEMP%\foo_out_chromecast-seconds.csv.
    bool write_seconds = false;
    // A test aid (a FOC_ALLOC_SITES build): our allocations by call stack from 10 s into
    // each stream to its end, to %TEMP%\foo_out_chromecast-alloc-sites.txt - a cast's
    // whole way (output, server, picture), which the picture test does not run.
    bool record_sites = false;
    // Which frames are given up (held: not drawn, not encoded) as too late: those the
    // device would reach before they could be sent. The others only to measure against
    // (a test aid, unlisted): none; or, as up to 0.0.82, those 10 s behind the sound.
    enum class LateRule : std::uint8_t { Device, None, BehindSound };
    LateRule late_rule = LateRule::Device;
    // Frames on demand: instead of following a clock that runs beside the sound, every
    // frame up to the sound that has arrived is made at once - the visualizer's clocks
    // stepped to the frame's time, one picture drawn there asked for and taken (see
    // VisualiserHost::step). Faster than real time while there is sound ahead (a stream's
    // start, a file made offline), in step with it after.
    bool stepped = false;
    // Pictures stay on the graphics card where they can (the encoder's input, and a
    // visualizer drawing on that card); off: all through memory.
    bool zero_copy = true;
    // The picture is the preview's layout (cover, text, times, progress) with the
    // visualizer in its place; composed on the encoder's graphics card (so only with
    // zero copy and a hardware encoder). Off: the visualizer alone, full size.
    bool layout = true;
    // A keyframe where a new cover shows in the layout (not within 2 s of another): the
    // frame is coded nearly as one anyway; the interval is counted from it.
    bool key_at_cover = true;
    // The size following how it keeps up (the Visualizers page's Auto, and its Prefer). (Kept
    // with the flags: no padding.)
    DrawAdapt draw_adapt = DrawAdapt::Off;
    // The visualizer drawn at this many eighths of its place each way (8: whole), scaled up
    // into it - with the layout, whose conversion scales; and (a test aid) its size
    // following how it keeps up from there (core/video/host/draw_scale.h).
    std::uint32_t draw_eighths = 8;
    // Drawn within this many thousand pixels instead (the Visualizers page's size; 0: none):
    // the same shape, never under half a side (draw_scale.h's drawn_within).
    std::uint32_t draw_budget_kpx = 0;
    // A test aid (unlisted): drawn at half from this second of a stream, whole again 15 s
    // later - a resize at a set time, whatever the visualizer does; 0: none.
    std::uint32_t resize_test_at = 0;
    // A resized visualizer's window painted again until its first picture at the new size
    // (a test aid to turn it off: foo_out_chromecast.video.draw_nudge 0).
    bool nudge_resized = true;
    // HEVC needs a device that decodes it (Chromecast Ultra, with Google TV, TVs with
    // Cast built in) and a hardware encoder; H.264 plays everywhere.
    video::Codec codec = video::Codec::H264;
    // HEVC only: Ten, Main10 - converted to 10 bits on the graphics card (8 bits where the
    // encoder will not).
    video::Depth depth = video::Depth::Eight;
    // How the encoder spends its bits (the Codec page).
    video::RateControl rate_control = video::RateControl::ConstantBitrate;
    // New pictures a second the visualizer is asked for (its FPS target on the Visualizers page;
    // 0: the frame rate): on demand one frame in so many gets a new one, live it draws at it.
    // (A byte, in the hole before the next four-byte member.)
    std::uint8_t draw_fps = 0;
    // A test aid (unlisted): every this many pictures given to the encoder kept as they were given,
    // for scoring the sent stream against (core/video/gpu/reference_copy.h); 0: none. (Also in the
    // hole.)
    std::uint8_t reference_every = 0;
    // The cast's figures drawn over its picture (component/video/osd/stats_osd.h), for testing: 0 none,
    // 1 on a panel, 2 a ground under each line (settings::StatsOverlay). (Also in the hole.)
    std::uint8_t stats_osd = 0;
    std::uint32_t quality = 0;           // 0-100, for RateControl::Quality
    std::uint32_t effort = 0;            // quality against speed, 0-100
    std::uint32_t keyframe_seconds = 2;  // a keyframe at least this often
    std::uint32_t references = 0;        // 0: the encoder's choice
    std::uint32_t level = 0;             // level_idc to tell the stream; 0: the lowest it fits
    std::uint32_t ceiling_kbps = 0;      // the most the stream may carry; 0: its level's ceiling
    // The layout around the visualizer, as the stream's format read it (Render > Layout).
    layout::LayoutChoice layout_choice{};
  };

  // The setup for a visualizer and the picture's format as kept (settings.h).
  [[nodiscard]] static Setup from(const GUID& visualiser, const settings::PictureFormat& format);

  // Starts the pipeline's thread, which starts the visualiser and the encoder.
  explicit VideoPipeline(const Setup& setup);
  ~VideoPipeline();
  VideoPipeline(const VideoPipeline&) = delete;
  VideoPipeline& operator=(const VideoPipeline&) = delete;
  VideoPipeline(VideoPipeline&&) = delete;
  VideoPipeline& operator=(VideoPipeline&&) = delete;

  // A new stream of sound begins, `start_seconds` into its track (after a seek; else 0).
  // Returns the queue its frames will arrive in; null if the pipeline is resting.
  [[nodiscard]] std::shared_ptr<video::VideoFrames> begin_stream(std::uint32_t sample_rate,
                                                                 std::uint32_t channels,
                                                                 double start_seconds = 0.0);
  // Sound just written to that stream: samples of all channels in turn.
  void sound(std::span<const audio_sample> interleaved);
  // No stream is being written any more (stop, seek): frames in the making are dropped.
  void end_streams();
  // What the visualiser should believe is playing.
  void set_track(const metadb_handle_ptr& track);
  // The lead the device's buffer is to have, in ms (its target): sizes what the encoded
  // frames are kept in - none is made further ahead.
  void set_lead(std::uint32_t lead_ms);
  // The device's buffer is being deepened at once by `cover_ms` (sound sent ahead for a
  // restart of foobar2000), which the sound takes about `within_ms` to do: the picture
  // gets there in that time too - one frame in k new, the fewest k its measured pace needs
  // (frames on demand). 0, 0: no longer.
  void bridge(std::uint32_t cover_ms, std::uint32_t within_ms);
  // How the visualizer draws, from `format` (its size limit or Auto, FPS target, Prefer), and
  // a capped quality's bitrate and quality: taken as it goes, within a second - the stream goes on.
  void retune(const settings::PictureFormat& format);
  // Another visualizer in this picture: its host swapped on the picture's thread (with `format`'s
  // drawing settings), the stream, encoder, card and layout going on. The caller decides it may
  // (nothing else about the picture changes with it).
  void switch_visualiser(const GUID& visualiser, const settings::PictureFormat& format);
  // Another layout (`format`'s layout_choice) in this picture: its composer and band made again on
  // the picture's thread, the stream, encoder and visualizer going on (settings_scope.h: Composer).
  void recompose(const settings::PictureFormat& format);

  // True once the picture cannot be made (no visualiser, no encoder): the sound
  // should go on without it. problem() says why, in a sentence.
  [[nodiscard]] bool failed() const;
  // No stream for a while: everything is let go and the thread has ended. A new stream
  // needs a fresh pipeline (begin_stream gives null).
  [[nodiscard]] bool resting() const;
  // Its output closed and it is kept for the next one (picture_keeper.h): from now it is
  // let go after Delay::PictureAfterOutput. adopt(): an output took it again.
  void orphan() noexcept;
  void adopt() noexcept;
  // A wait was changed (delays.h): it reckons again when it is to be let go.
  void nudge() noexcept;
  [[nodiscard]] std::string problem() const;

 private:
  class Worker;
  std::shared_ptr<Worker> worker_;
};

}  // namespace foc
