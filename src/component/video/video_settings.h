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
inline constexpr const char* kPictureFailedPrefix = "foo_out_chromecast.video.failed_at.";

// The picture as cast, for now fixed: full HD, 60 frames a second.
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

// Whether the picture failed on this device since the switch was last turned on.
[[nodiscard]] inline bool picture_failed_on(const std::string& device) {
  const auto store = fb2k::configStore::get();
  const std::string key = std::string(kPictureFailedPrefix) + device;
  return store->getConfigInt(key.c_str(), -1) == store->getConfigInt(kSendPictureTurnsKey, 0);
}

inline void note_picture_failed_on(const std::string& device) {
  const auto store = fb2k::configStore::get();
  const std::string key = std::string(kPictureFailedPrefix) + device;
  store->setConfigInt(key.c_str(), store->getConfigInt(kSendPictureTurnsKey, 0));
}

}  // namespace foc::video_settings
