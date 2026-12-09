// Where the picture's settings are kept (foobar2000's configuration store), in one
// place for the preview, the visualiser host and the output.
#pragma once

#include <SDK/foobar2000.h>

#include <SDK/configStore.h>

#include <atomic>
#include <cstdint>
#include <string>

namespace foc::video_settings {

// The visualiser chosen (an element's identifier); none: the built-in spectrum.
inline constexpr const char* kVisualiserKey = "foo_out_chromecast.video.visualiser";
// Each hosted element's own settings, under its identifier.
inline constexpr const char* kElementSettingsPrefix = "foo_out_chromecast.video.element.";
// Whether the preview draws the visualiser the way the cast will: through a private copy.
inline constexpr const char* kAsCastKey = "foo_out_chromecast.video.preview_as_cast";
// Whether the output sends a picture with the sound. Off unless turned on.
inline constexpr const char* kSendPictureKey = "foo_out_chromecast.video.send_picture";
// Counts how often that switch was turned on. A device whose picture failed stays
// without one until the switch is turned on again: it remembers the count it failed at.
inline constexpr const char* kSendPictureTurnsKey = "foo_out_chromecast.video.send_picture_turns";
// (Until 0.0.73: "foo_out_chromecast.video.failed_at.<device>", the turn alone. Not read
// any more: what an older version noted is forgotten, which is a try for the device.)
inline constexpr const char* kPictureFailedWithPrefix = "foo_out_chromecast.video.failed_with.";

// The picture's shipped format: full HD, 60 frames a second, 8 Mbit/s - the defaults
// Preferences start from (settings.cpp default_picture_format), and what the Video page
// shows until a stream tells its own. A stream's timing comes from its own rate
// (core/video/stream/frame_timing.h), never from these.
inline constexpr std::uint32_t kWidth = 1920;
inline constexpr std::uint32_t kHeight = 1080;
inline constexpr std::uint32_t kFramesPerSecond = 60;
inline constexpr std::uint32_t kKbps = 8000;

}  // namespace foc::video_settings

namespace foc {
// Whether foobar2000 plays through the Chromecast output (output_chromecast.cpp).
// Main thread only.
[[nodiscard]] bool chromecast_output_selected();

// A setting of the cast changed that a running stream cannot take over: if the
// Chromecast output is playing (and can seek), its stream is started again where it is
// (a seek to the same place) and the new one follows the new settings - a moment of
// silence, then sound and picture again. Main thread only.
void restart_stream_in_place();

// Only how the visualizer draws changed (the Visualizers page: its Render, FPS target,
// Prefer): the running picture takes the new values as it goes - no new stream. Any thread.
void retune_picture_in_place();

// Another visualizer chosen (the Visualizers page, the preview): a playing cast swaps it into its
// running picture, the stream going on, where nothing else changes with it; else it starts its
// stream again in place (restart_stream_in_place). Any thread.
void switch_visualiser_in_place();
}  // namespace foc

namespace foc::video_settings {

[[nodiscard]] inline std::string element_settings_key(const GUID& element) {
  return std::string(kElementSettingsPrefix) + pfc::print_guid(element).c_str();
}

// A hosted element's own settings (kept under element_settings_key) changed: counted,
// so that a running cast's host reads them again (vis_host.cpp). Any thread.
[[nodiscard]] std::atomic<std::uint64_t>& element_settings_revision() noexcept;

[[nodiscard]] inline bool send_picture() {
  return fb2k::configStore::get()->getConfigBool(kSendPictureKey, false);
}

// Turns the picture on or off. Turning it on gives every device another try.
inline void set_send_picture(bool send) {
  const auto store = fb2k::configStore::get();
  store->setConfigBool(kSendPictureKey, send);
  if (send) {
    store->setConfigInt(kSendPictureTurnsKey, store->getConfigInt(kSendPictureTurnsKey, 0) + 1);
  }
}

// What is kept of a picture's failure on a device: at which turn of the switch, and
// `with` what - the visualizer and the format, as text.
[[nodiscard]] inline std::string picture_failure_note(std::string_view with) {
  return std::to_string(fb2k::configStore::get()->getConfigInt(kSendPictureTurnsKey, 0)) + "\t" +
         std::string(with);
}

// Whether the picture failed on this device since the switch was last turned on - `with`
// this visualizer and this format. Another visualizer, or another format, is another
// try by itself. (Until 0.0.73 any failure kept the device without a picture until the
// switch was turned off and on: 2026-12-02, the user's player - a visualizer was
// refused, the user chose another, and the device still got sound alone: "video
// regression, not seeing video casting, only audio".)
[[nodiscard]] inline bool picture_failed_on(const std::string& device, std::string_view with) {
  const std::string key = std::string(kPictureFailedWithPrefix) + device;
  const fb2k::stringRef kept = fb2k::configStore::get()->getConfigString(key.c_str(), "");
  return picture_failure_note(with) == kept->c_str();
}

inline void note_picture_failed_on(const std::string& device, std::string_view with) {
  const std::string key = std::string(kPictureFailedWithPrefix) + device;
  fb2k::configStore::get()->setConfigString(key.c_str(), picture_failure_note(with).c_str());
}

}  // namespace foc::video_settings
