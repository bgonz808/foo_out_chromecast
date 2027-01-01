// User-facing settings, exposed under Preferences > Advanced > Playback >
// Chromecast output. Advanced Preferences entries are plain compiled-in service
// objects, so the component needs no dialog resources or UI code of its own.
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <string>

#include "component/video/layout/layout_choice.h"
#include "core/timing/delays.h"

namespace foc::settings {

// TCP port of the HTTP stream server; 0 lets the system pick one.
[[nodiscard]] std::uint16_t http_port();
// How far ahead of real time the device may buffer, in milliseconds (0 = unlimited).
[[nodiscard]] std::uint32_t lead_ms();
// Playing time sent to the device per network send, in milliseconds.
[[nodiscard]] std::uint32_t send_interval_ms();
// Seconds between position checks during steady playback.
[[nodiscard]] std::uint32_t position_check_seconds();
// Sample rate every stream is converted to; 0 keeps the source rate.
[[nodiscard]] unsigned forced_sample_rate();
// Extra devices entered by hand: "[Name=]host[:port]; ...".
[[nodiscard]] std::string manual_devices();

// Title-formatting patterns for what a device with a screen shows.
[[nodiscard]] std::string title_format();
[[nodiscard]] std::string artist_format();
[[nodiscard]] std::string album_format();
// true: one stream per track, so the device's screen (title, artwork, progress bar)
// follows the track, with a short silence at each track change.
// false: one continuous gapless stream; the screen stays on the first track.
[[nodiscard]] bool stream_per_track();
// Send FLAC (lossless, fewer bytes) instead of WAV.
[[nodiscard]] bool stream_flac();
// When foobar2000 closes mid-playback: leave the device playing and pick up on restart.
[[nodiscard]] bool resume_on_restart();
// Deepen the device's buffer automatically after delivery outages.
[[nodiscard]] bool adaptive_lead();
// Send the track's front cover to devices with a screen.
[[nodiscard]] bool show_cover_art();

// true: the foobar2000 volume slider sets the device's own volume.
// false: the slider attenuates the stream and the device volume is left alone.
[[nodiscard]] bool control_device_volume();
// Receiver application the device runs; Google's Default Media Receiver unless the
// user registered their own.
[[nodiscard]] std::string receiver_app_id();
// Fixed attenuation applied to the audio itself, in dB (0 = none). Headroom that no
// volume control can exceed.
[[nodiscard]] std::uint32_t stream_attenuation_db();
// Highest device volume step (0-100) the plugin will ever send.
[[nodiscard]] std::uint32_t device_volume_limit();
// Return the device to its idle screen when playback stops.
[[nodiscard]] bool stop_app_on_close();
// The cast picture's frames are asked of the visualizer one by one, each drawn for its
// own time (VideoPipeline::Setup::stepped), instead of taken as it draws them.
[[nodiscard]] bool picture_on_demand();
// The sound goes out in 16 bits instead of 24 (a device that cannot play 24).
[[nodiscard]] bool sixteen_bits();

// The waits of core/timing/delays.h as the configuration has them (at the start), and
// one of them changed on the Resources page: in use at once, and kept.
void load_delays();
void save_delay(delays::Delay delay, std::chrono::milliseconds value);
[[nodiscard]] bool debug_logging();
// A skip (or seek) plays the new stream as an item of the device's playing queue
// instead of loading it afresh: the device keeps its player, and starts sooner.
[[nodiscard]] bool skip_in_queue();

// How the encoder spends its bits.
enum class PictureRate : std::uint8_t {
  Constant,  // the bitrate, steadily
  Variable,  // the bitrate on average, up to twice it where the picture needs it
  Quality,   // a quality (quality), the bitrate following
  // A quality, never over the bitrate (a second): kept by the component a frame at a time, so
  // both can be changed while casting. (Listed first on the Codec page: "Quality VBR".)
  CappedQuality
};
// The cast's own figures over its picture (component/video/osd/stats_osd.h), for testing: on one
// panel, or a ground under each line.
enum class StatsOverlay : std::uint8_t { Off, Panel, Lines };

// Speed against quality: the three levels encoders really have.
enum class PictureSpeed : std::uint8_t { Faster, Balanced, Better };

// Audio rate shedding (FLAC only): the sound's low bits it hides left out, a stream that would
// not get through made smaller (core/sound/adaptive_shed.h).
enum class RateShed : std::uint8_t {
  Off,    // lossless always, in long blocks
  Auto,   // lossless until the link falls short, after the picture's own shedding
  Force,  // shed always, at the deepest level: to try it
};

// The analyses' tops the Codec page offers, the shed's own first (sound::kShedTopHz).
inline constexpr std::array<std::uint32_t, 3> kShedTops{16000, 14000, 12000};

// The sound's format (the Codec page's Audio rows - in Advanced until 0.0.88, under the
// same names, so what was set there is kept).
struct SoundFormat {
  bool flac = true;                  // FLAC (lossless, about a third fewer bytes), or WAV
  bool sixteen_bits = false;         // 16 bits instead of 24 (a device that cannot play 24)
  unsigned sample_rate = 0;          // every stream converted to this; 0: as the track
  std::uint32_t attenuation_db = 0;  // the sound itself lowered by this (headroom)
  RateShed rate_shed = RateShed::Auto;
  std::uint32_t shed_deepest = 5;  // the adaptive shed's level: Auto goes no deeper, Force sheds at it
  bool shed_shaped = true;         // its noise shaped to follow the sound
  // Its top follows the music: lower under a master's cut (to 12 kHz). Only with the first top.
  bool shed_follows = true;
  std::uint32_t shed_top_hz = kShedTops.front();  // the top of what it reads (kShedTops)
  // FLAC's variable block size: 4096-frame blocks while lossless, 512 while shed, turned within the
  // stream (else fixed: 512 all through when it sheds). Its frames are numbered by their samples,
  // which FFmpeg reads under 2^31: a stream near that is renewed (FlacEncoder::Format::variable_blocks).
  bool variable_blocks = true;
  friend bool operator==(const SoundFormat&, const SoundFormat&) = default;
};
inline constexpr std::array<unsigned, 5> kSampleRateChoices{0, 44100, 48000, 88200, 96000};
inline constexpr unsigned kMostSampleRate = 192000;
inline constexpr std::uint32_t kMostAttenuationDb = 60;
[[nodiscard]] SoundFormat sound_format();
[[nodiscard]] SoundFormat default_sound_format() noexcept;
void save_sound_format(const SoundFormat& format);

// The cast picture's format and the encoder's tunables (the Codec page).
struct PictureFormat {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t frames_per_second = 0;
  std::uint32_t kbps = 0;
  bool zero_copy = true;  // kept on the graphics card where it can be
  bool layout = true;     // cover, text and progress around the visualizer
  bool hevc = false;      // HEVC instead of H.264 (a device that plays it)
  // HEVC at 10 bits (Main10): the 8-bit pictures converted to 10-bit video as the last step
  // on the graphics card - fewer bands in smooth shades (core/video/codec.h's Depth). On: the
  // same watts, ~4% more processor time, a fifth of the banding (measured 2026-12-24); 8-bit
  // where the encoder refuses it, without Zero copy, or on a device where it failed.
  bool ten_bit = true;
  bool key_at_cover = true;  // a keyframe where a new cover shows (the interval counted from it)
  StatsOverlay stats_overlay = StatsOverlay::Off;  // (in the hole before draw_eighths)
  // The visualizer drawn at this many eighths of its place each way, scaled up into it
  // (8: whole; 6, 4: the Codec page's 3/4 and Half) - for one that falls behind.
  std::uint32_t draw_eighths = 8;
  // A test aid (unlisted: foo_out_chromecast.picture_draw_smaller): the size follows how it
  // keeps up (core/video/host/draw_scale.h). Off: a live resize stalled projectM for ~8 s
  // and the trigger took the encoder's held-back frames for the visualizer's (2026-12-06).
  bool draw_smaller = false;
  PictureRate rate = PictureRate::Constant;
  PictureSpeed speed = PictureSpeed::Faster;
  // Falling behind with its size Auto: its FPS kept (the size gives way at once), or its
  // resolution (the size only far behind). Set where a stream begins (visualizers::apply_to).
  bool prefer_fps = true;
  std::uint32_t quality = 0;           // 1-100, for PictureRate::Quality
  std::uint32_t keyframe_seconds = 0;  // a keyframe at least this often
  std::uint32_t references = 0;        // frames a frame may refer to; 0: the encoder's choice
  std::uint32_t level = 0;             // level_idc the stream is told; 0: the lowest it fits (Auto)
  // The most kbit/s the picture's stream may carry in any rate mode; 0: the ceiling of
  // its codec level (core/video/encode/level_limits.h). Unlisted for now - a figure a
  // device at a time is to be found for, by trying
  // (foo_out_chromecast.picture_ceiling_kbps).
  std::uint32_t ceiling_kbps = 0;
  // The visualizer drawn within this many thousand pixels (its size on the Visualizers page:
  // core/video/host/visualizer_defaults.h); 0: its place. Not kept here: set per visualizer
  // where a stream begins (visualizers::apply_to).
  std::uint32_t draw_budget_kpx = 0;
  // New pictures a second the visualizer is asked for (its FPS target there); 0: the frame
  // rate. Set per visualizer where a stream begins, as the budget.
  std::uint32_t draw_fps = 0;
  // The layout around the visualizer (Render > Layout), as read where the stream begins: part of
  // the picture's format, so a change makes a fresh picture (Apply's restart in place keeps the
  // running pipeline only while the format is the same).
  ::foc::layout::LayoutChoice layout_choice{};
  bool operator==(const PictureFormat&) const = default;
};

// The choices the Codec page offers, and the limits of what is kept.
inline constexpr std::array<std::uint32_t, 4> kPictureHeights{720, 1080, 1440, 2160};
inline constexpr std::array<std::uint32_t, 5> kPictureRates{24, 25, 30, 50, 60};
inline constexpr std::uint32_t kLeastPictureKbps = 1000;
inline constexpr std::uint32_t kMostPictureKbps = 40000;
inline constexpr std::uint32_t kLeastQuality = 1;
inline constexpr std::uint32_t kMostQuality = 100;
// (15-60 s since 0.0.99: a connection that starts part-way, or loses frames, gets a
// keyframe at once whatever the interval; 8 s costs ~5 % of a simple picture's bitrate,
// 60 s ~0.7 % - measured at 2160p, 2026-12-06.)
inline constexpr std::array<std::uint32_t, 7> kKeyframeChoices{1, 2, 4, 8, 15, 30, 60};
inline constexpr std::uint32_t kMostReferences = 4;

[[nodiscard]] PictureFormat picture_format();          // as kept
[[nodiscard]] PictureFormat default_picture_format();  // as shipped
void save_picture_format(const PictureFormat& format);
// The 16:9 width for a height, even (720 -> 1280, 1080 -> 1920, 2160 -> 3840).
[[nodiscard]] std::uint32_t width_for(std::uint32_t height) noexcept;
// The encoder's quality-against-speed value (0-100) for a speed.
[[nodiscard]] std::uint32_t effort_of(PictureSpeed speed) noexcept;

}  // namespace foc::settings
