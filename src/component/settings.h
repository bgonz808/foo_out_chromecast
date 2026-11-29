// User-facing settings, exposed under Preferences > Advanced > Playback >
// Chromecast output. Advanced Preferences entries are plain compiled-in service
// objects, so the component needs no dialog resources or UI code of its own.
#pragma once

#include <cstdint>
#include <string>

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
[[nodiscard]] bool debug_logging();
// A skip (or seek) plays the new stream as an item of the device's playing queue
// instead of loading it afresh: the device keeps its player, and starts sooner.
[[nodiscard]] bool skip_in_queue();

// The cast picture's format, as set in Advanced (H.264).
struct PictureFormat {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t frames_per_second = 0;
  std::uint32_t kbps = 0;
  bool zero_copy = true;  // kept on the graphics card where it can be
  bool layout = true;     // cover, text and progress around the visualizer
  bool hevc = false;      // HEVC instead of H.264 (a device that plays it)
  bool operator==(const PictureFormat&) const = default;
};
[[nodiscard]] PictureFormat picture_format();

}  // namespace foc::settings
