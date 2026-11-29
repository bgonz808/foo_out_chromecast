#include "settings.h"

#include <SDK/foobar2000.h>

#include <SDK/advconfig_impl.h>

#include <algorithm>
#include <limits>

#include "core/cast_session.h"

namespace foc::settings {
namespace {

constexpr GUID kBranchGuid = {0x7d612a34, 0xd629, 0x4fbc, {0x8d, 0xc1, 0x46, 0x22, 0xa9, 0x73, 0x71, 0x9a}};
constexpr GUID kHttpPortGuid = {0x27588ab9, 0xc12a, 0x43fe, {0x80, 0x97, 0xbc, 0xe4, 0x85, 0xb6, 0xc6, 0x32}};
constexpr GUID kLeadGuid = {0xb16a5635, 0xa85f, 0x4a2f, {0x90, 0x69, 0x6f, 0x03, 0x14, 0xea, 0xfd, 0xb0}};
constexpr GUID kSampleRateGuid = {
    0xfda69123, 0xe9bc, 0x4357, {0x85, 0xd7, 0xc6, 0xff, 0x26, 0x4d, 0xb4, 0x2a}};
constexpr GUID kManualGuid = {0xa3571650, 0xe94e, 0x4283, {0x98, 0x6a, 0x44, 0x61, 0x97, 0xfc, 0x00, 0xa2}};
constexpr GUID kTitleGuid = {0xf87eb3fd, 0x8437, 0x4ef4, {0xb3, 0xfb, 0xe7, 0xca, 0xa4, 0x57, 0x96, 0x19}};
constexpr GUID kArtistGuid = {0x5560e47b, 0xa725, 0x448a, {0xa5, 0xe2, 0xe4, 0xfe, 0xa8, 0xe7, 0x22, 0xaa}};
constexpr GUID kAlbumGuid = {0xa132a10b, 0x4863, 0x4546, {0x9d, 0x42, 0x10, 0x3a, 0xad, 0x0d, 0x9e, 0x9b}};
constexpr GUID kCoverArtGuid = {0xee63b895, 0xf602, 0x49ef, {0x92, 0xc9, 0xf0, 0x25, 0x82, 0xe0, 0x30, 0xa4}};
constexpr GUID kAppIdGuid = {0x3c545941, 0x4c75, 0x416b, {0x91, 0x39, 0x5c, 0x4d, 0x21, 0x7f, 0x27, 0x7a}};
constexpr GUID kAdaptiveLeadGuid = {
    0x04f2f695, 0x0351, 0x4bc7, {0xb8, 0xff, 0xee, 0x70, 0x81, 0x49, 0x8c, 0x94}};
constexpr GUID kResumeGuid = {0x87eedb46, 0x35be, 0x40c7, {0x8b, 0x9a, 0x0b, 0xf0, 0x15, 0xa0, 0xb2, 0x16}};
constexpr GUID kFlacGuid = {0x5868453f, 0x2033, 0x4a04, {0xa3, 0xbd, 0x8f, 0x55, 0x91, 0xca, 0x1f, 0xc0}};
constexpr GUID kPerTrackGuid = {0x23972972, 0x03cc, 0x42e6, {0xb5, 0x9b, 0xaf, 0x5f, 0x5d, 0x68, 0x2a, 0x78}};
constexpr GUID kSendIntervalGuid = {
    0x62121c48, 0x1eb6, 0x45c8, {0x99, 0xfe, 0xb6, 0x99, 0xbc, 0x66, 0xa4, 0x3e}};
constexpr GUID kDeviceVolumeGuid = {
    0x8ae84cf9, 0xd60e, 0x44de, {0xad, 0x8a, 0x7d, 0x8f, 0x69, 0x43, 0x94, 0xc5}};
constexpr GUID kVolumeLimitGuid = {
    0x3efb8c26, 0x24d7, 0x48dc, {0xaf, 0x3e, 0xf7, 0x83, 0x8e, 0xb7, 0xb7, 0x04}};
constexpr GUID kAttenuationGuid = {
    0x0b046379, 0x484b, 0x4c75, {0xa9, 0xb1, 0xa6, 0x34, 0xfb, 0xeb, 0x24, 0xee}};
constexpr GUID kPositionCheckGuid = {
    0x743e9012, 0x420a, 0x4bed, {0xb1, 0xa9, 0x00, 0x97, 0x71, 0x61, 0xc1, 0xdb}};
constexpr GUID kStopAppGuid = {0x274faa45, 0x253d, 0x4fb4, {0x92, 0xfd, 0x44, 0x3d, 0x9b, 0x00, 0x5f, 0xcb}};
constexpr GUID kDebugGuid = {0xdd043e9b, 0xc61d, 0x450d, {0x8a, 0x1b, 0x17, 0xd2, 0x1b, 0xf8, 0xce, 0xcf}};
constexpr GUID kSkipInQueueGuid = {
    0x95398a9e, 0x57fa, 0x4537, {0x82, 0x74, 0xe3, 0x78, 0x1e, 0x65, 0x2b, 0xdc}};
constexpr GUID kPictureHeightGuid = {
    0x3c0e8a51, 0x6f2d, 0x4b87, {0x9a, 0x14, 0x52, 0xd8, 0x6e, 0x1f, 0x7b, 0x30}};
constexpr GUID kPictureRateGuid = {
    0x8b47d2e6, 0x1a93, 0x4c05, {0xb6, 0x2e, 0x0d, 0x7f, 0x91, 0xa3, 0x58, 0xc4}};
constexpr GUID kPictureKbpsGuid = {
    0x5e91c3a8, 0x7d24, 0x4f6b, {0x83, 0x0a, 0xe7, 0x4b, 0x2c, 0x69, 0xd1, 0x15}};
constexpr GUID kPictureZeroCopyGuid = {
    0xbd69fb75, 0xc041, 0x4748, {0xba, 0x7f, 0xe7, 0x17, 0xd7, 0x89, 0x99, 0x58}};
constexpr GUID kPictureHevcGuid = {
    0xade893ce, 0x082b, 0x4e38, {0x90, 0x4f, 0x5a, 0x8a, 0x5b, 0xa5, 0xea, 0x6b}};
constexpr GUID kPictureLayoutGuid = {
    0xe689286f, 0x317b, 0x4b19, {0x88, 0x71, 0x16, 0x9c, 0x1e, 0x5e, 0xe9, 0xa7}};

constexpr std::uint64_t kMaxPort = std::numeric_limits<std::uint16_t>::max();
// Deep by default: it is what carries playback through network drops and restarts.
constexpr std::uint64_t kDefaultLeadMs = 20000;
constexpr std::uint64_t kMaxLeadMs = 60000;
constexpr std::uint64_t kMaxSampleRate = 192000;
constexpr std::uint64_t kMaxVolumePercent = 100;
constexpr std::uint64_t kMaxAttenuationDb = 60;
// Measured on a device: a fifth of the wakeups of 50 ms, with no drawback found.
constexpr std::uint64_t kDefaultSendIntervalMs = 250;
constexpr std::uint64_t kMinSendIntervalMs = 10;
constexpr std::uint64_t kMaxSendIntervalMs = 1000;
constexpr std::uint64_t kDefaultPositionCheckSeconds = 30;
constexpr std::uint64_t kMaxPositionCheckSeconds = 300;

// Sort order of the entries within the branch.
constexpr double kPriorityManual = 0;
constexpr double kPriorityHttpPort = 1;
constexpr double kPriorityLead = 2;
constexpr double kPrioritySampleRate = 3;
constexpr double kPrioritySendInterval = 2.5;
constexpr double kPriorityPositionCheck = 2.7;
constexpr double kPriorityDeviceVolume = 4;
constexpr double kPriorityVolumeLimit = 4.5;
constexpr double kPriorityAttenuation = 4.7;
constexpr double kPriorityStopApp = 5;
constexpr double kPriorityTitle = 6;
constexpr double kPriorityArtist = 7;
constexpr double kPriorityAlbum = 8;
constexpr double kPriorityCoverArt = 9;
constexpr double kPriorityPerTrack = 10;
constexpr double kPriorityFlac = 3.5;
constexpr double kPriorityResume = 5.5;
constexpr double kPriorityAdaptiveLead = 2.2;
constexpr double kPriorityAppId = 11;
constexpr double kPriorityDebug = 12;
constexpr double kPrioritySkipInQueue = 10.5;
constexpr double kPriorityPictureHeight = 10.6;
constexpr double kPriorityPictureRate = 10.7;
constexpr double kPriorityPictureKbps = 10.8;
constexpr double kPriorityPictureZeroCopy = 10.9;
constexpr double kPriorityPictureLayout = 10.55;
constexpr double kPriorityPictureHevc = 10.58;
// The cast picture's format: defaults and limits.
constexpr std::uint64_t kPictureHeight = 1080;
constexpr std::uint64_t kLowestPicture = 360;
constexpr std::uint64_t kHighestPicture = 2160;
constexpr std::uint64_t kPictureRate = 60;
constexpr std::uint64_t kSlowestPicture = 24;
constexpr std::uint64_t kPictureKbps = 8000;
constexpr std::uint64_t kLeastPictureKbps = 1000;
constexpr std::uint64_t kMostPictureKbps = 40000;

// guid_branch_playback is a constant-initialised GUID in the SDK, so reading it
// during static initialisation has no ordering hazard.
// NOLINTNEXTLINE(cppcoreguidelines-interfaces-global-init)
advconfig_branch_factory g_branch("Chromecast output", kBranchGuid, advconfig_branch::guid_branch_playback,
                                  0);

advconfig_string_factory g_manual("Extra devices ([Name=]host[:port]; ...)",
                                  "foo_out_chromecast.manual_devices", kManualGuid, kBranchGuid,
                                  kPriorityManual, "");
advconfig_integer_factory g_http_port("HTTP port (0 = automatic)", "foo_out_chromecast.http_port",
                                      kHttpPortGuid, kBranchGuid, kPriorityHttpPort, 0, 0, kMaxPort);
advconfig_integer_factory g_lead("Device buffer lead (ms, up to 60000; 0 = unlimited)",
                                 "foo_out_chromecast.lead_ms", kLeadGuid, kBranchGuid, kPriorityLead,
                                 kDefaultLeadMs, 0, kMaxLeadMs);
advconfig_integer_factory g_sample_rate("Force sample rate (Hz, 0 = keep source)",
                                        "foo_out_chromecast.sample_rate", kSampleRateGuid, kBranchGuid,
                                        kPrioritySampleRate, 0, 0, kMaxSampleRate);
advconfig_integer_factory g_send_interval("Send interval (ms, 10-1000)",
                                          "foo_out_chromecast.send_interval_ms", kSendIntervalGuid,
                                          kBranchGuid, kPrioritySendInterval, kDefaultSendIntervalMs,
                                          kMinSendIntervalMs, kMaxSendIntervalMs);
advconfig_checkbox_factory g_device_volume("Volume slider sets device volume",
                                           "foo_out_chromecast.device_volume", kDeviceVolumeGuid, kBranchGuid,
                                           kPriorityDeviceVolume, false);
advconfig_integer_factory g_volume_limit("Device volume limit (step, 0-100)",
                                         "foo_out_chromecast.device_volume_limit", kVolumeLimitGuid,
                                         kBranchGuid, kPriorityVolumeLimit, kMaxVolumePercent, 0,
                                         kMaxVolumePercent);
advconfig_integer_factory g_attenuation("Stream attenuation (dB, 0-60)", "foo_out_chromecast.attenuation_db",
                                        kAttenuationGuid, kBranchGuid, kPriorityAttenuation, 0, 0,
                                        kMaxAttenuationDb);
advconfig_integer_factory g_position_check("Position check interval (s, 1-300)",
                                           "foo_out_chromecast.position_check_s", kPositionCheckGuid,
                                           kBranchGuid, kPriorityPositionCheck, kDefaultPositionCheckSeconds,
                                           1, kMaxPositionCheckSeconds);
advconfig_checkbox_factory g_stop_app("Close receiver app when playback stops", "foo_out_chromecast.stop_app",
                                      kStopAppGuid, kBranchGuid, kPriorityStopApp, true);
advconfig_string_factory g_title("Screen title (title formatting)", "foo_out_chromecast.title_format",
                                 kTitleGuid, kBranchGuid, kPriorityTitle, "%title%");
advconfig_string_factory g_artist("Screen artist (title formatting)", "foo_out_chromecast.artist_format",
                                  kArtistGuid, kBranchGuid, kPriorityArtist, "%artist%");
advconfig_string_factory g_album("Screen album (title formatting)", "foo_out_chromecast.album_format",
                                 kAlbumGuid, kBranchGuid, kPriorityAlbum, "%album%");
advconfig_checkbox_factory g_cover_art("Show cover art", "foo_out_chromecast.cover_art", kCoverArtGuid,
                                       kBranchGuid, kPriorityCoverArt, true);
advconfig_checkbox_factory g_adaptive_lead("Deepen the device buffer when the network stalls (up to 60 s)",
                                           "foo_out_chromecast.adaptive_lead", kAdaptiveLeadGuid, kBranchGuid,
                                           kPriorityAdaptiveLead, true);
advconfig_checkbox_factory g_resume("Keep the device playing when foobar2000 closes, and resume on restart",
                                    "foo_out_chromecast.resume_on_restart", kResumeGuid, kBranchGuid,
                                    kPriorityResume, true);
advconfig_checkbox_factory g_flac("Send FLAC instead of WAV (lossless, about a third fewer bytes)",
                                  "foo_out_chromecast.flac", kFlacGuid, kBranchGuid, kPriorityFlac, false);
advconfig_checkbox_factory g_per_track("Update screen on track change (~0.5s silence between tracks)",
                                       "foo_out_chromecast.per_track", kPerTrackGuid, kBranchGuid,
                                       kPriorityPerTrack, false);
advconfig_string_factory g_app_id("Receiver app ID (default CC1AD845)", "foo_out_chromecast.app_id",
                                  kAppIdGuid, kBranchGuid, kPriorityAppId, "CC1AD845");
advconfig_checkbox_factory g_skip_in_queue("Skips stay in the device's queue (faster start; experimental)",
                                           "foo_out_chromecast.skip_in_queue", kSkipInQueueGuid, kBranchGuid,
                                           kPrioritySkipInQueue, false);
advconfig_integer_factory g_picture_height("Cast picture: height (720, 1080, 1440 or 2160; width 16:9)",
                                           "foo_out_chromecast.picture_height", kPictureHeightGuid,
                                           kBranchGuid, kPriorityPictureHeight, kPictureHeight,
                                           kLowestPicture, kHighestPicture);
advconfig_integer_factory g_picture_rate("Cast picture: frames a second (24-60)",
                                         "foo_out_chromecast.picture_rate", kPictureRateGuid, kBranchGuid,
                                         kPriorityPictureRate, kPictureRate, kSlowestPicture, kPictureRate);
advconfig_integer_factory g_picture_kbps("Cast picture: bitrate (kbit/s, 1000-40000)",
                                         "foo_out_chromecast.picture_kbps", kPictureKbpsGuid, kBranchGuid,
                                         kPriorityPictureKbps, kPictureKbps, kLeastPictureKbps,
                                         kMostPictureKbps);
// On: pictures stay on the graphics card from the visualizer to the encoder where they
// can. Off: every picture comes back to memory (as before 0.0.47), should a graphics
// driver not cope.
advconfig_checkbox_factory g_picture_zero_copy("Cast picture: keep on the graphics card (zero copy)",
                                               "foo_out_chromecast.picture_zero_copy", kPictureZeroCopyGuid,
                                               kBranchGuid, kPriorityPictureZeroCopy, true);
// On: the cast picture is the preview's layout (the visualizer above; cover, text, times
// and progress below). Off: the visualizer alone, full size.
advconfig_checkbox_factory g_picture_layout("Cast picture: cover, text and progress",
                                            "foo_out_chromecast.picture_layout", kPictureLayoutGuid,
                                            kBranchGuid, kPriorityPictureLayout, true);
// HEVC: about half H.264's bitrate for the same picture, on devices that decode it
// (Chromecast Ultra, Chromecast with Google TV, TVs with Cast built in) and with a
// hardware HEVC encoder in this PC.
advconfig_checkbox_factory g_picture_hevc("Cast picture: HEVC (devices that play it, e.g. Chromecast Ultra)",
                                          "foo_out_chromecast.picture_hevc", kPictureHevcGuid, kBranchGuid,
                                          kPriorityPictureHevc, false);
advconfig_checkbox_factory g_debug("Log protocol details to console", "foo_out_chromecast.debug", kDebugGuid,
                                   kBranchGuid, kPriorityDebug, false);

std::string text_of(advconfig_string_factory& entry) {
  return {entry.get().c_str()};
}

}  // namespace

std::uint16_t http_port() {
  return static_cast<std::uint16_t>(std::min<std::uint64_t>(g_http_port.get(), kMaxPort));
}

std::uint32_t lead_ms() {
  return static_cast<std::uint32_t>(std::min<std::uint64_t>(g_lead.get(), kMaxLeadMs));
}

std::uint32_t position_check_seconds() {
  return static_cast<std::uint32_t>(
      std::clamp<std::uint64_t>(g_position_check.get(), 1, kMaxPositionCheckSeconds));
}

std::uint32_t send_interval_ms() {
  return static_cast<std::uint32_t>(
      std::clamp<std::uint64_t>(g_send_interval.get(), kMinSendIntervalMs, kMaxSendIntervalMs));
}

unsigned forced_sample_rate() {
  return static_cast<unsigned>(std::min<std::uint64_t>(g_sample_rate.get(), kMaxSampleRate));
}

std::string manual_devices() {
  return text_of(g_manual);
}

std::string title_format() {
  return text_of(g_title);
}

std::string artist_format() {
  return text_of(g_artist);
}

std::string album_format() {
  return text_of(g_album);
}

bool adaptive_lead() {
  return g_adaptive_lead.get();
}

bool resume_on_restart() {
  return g_resume.get();
}

bool stream_flac() {
  return g_flac.get();
}

bool stream_per_track() {
  return g_per_track.get();
}

bool show_cover_art() {
  return g_cover_art.get();
}

bool control_device_volume() {
  return g_device_volume.get();
}

std::string receiver_app_id() {
  // Application ids are short alphanumeric tokens; anything else falls back to the
  // stock receiver rather than sending the device something it cannot launch.
  constexpr std::size_t kMaxLength = 16;
  std::string id = text_of(g_app_id);
  const bool valid = !id.empty() && id.size() <= kMaxLength && std::ranges::all_of(id, [](char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
  });
  return valid ? id : std::string(kDefaultMediaReceiverAppId);
}

std::uint32_t stream_attenuation_db() {
  return static_cast<std::uint32_t>(std::min<std::uint64_t>(g_attenuation.get(), kMaxAttenuationDb));
}

std::uint32_t device_volume_limit() {
  return static_cast<std::uint32_t>(std::min<std::uint64_t>(g_volume_limit.get(), kMaxVolumePercent));
}

bool stop_app_on_close() {
  return g_stop_app.get();
}

bool debug_logging() {
  return g_debug.get();
}

bool skip_in_queue() {
  return g_skip_in_queue.get();
}

PictureFormat picture_format() {
  constexpr std::uint64_t kWide = 16;
  constexpr std::uint64_t kHigh = 9;
  const auto height = static_cast<std::uint32_t>(g_picture_height.get() & ~std::uint64_t{1});
  // 16:9, rounded to an even number of pixels (720 -> 1280, 1080 -> 1920, 2160 -> 3840).
  const auto width =
      static_cast<std::uint32_t>((((std::uint64_t{height} * kWide) / kHigh) + 1) & ~std::uint64_t{1});
  return PictureFormat{.width = width,
                       .height = height,
                       .frames_per_second = static_cast<std::uint32_t>(g_picture_rate.get()),
                       .kbps = static_cast<std::uint32_t>(g_picture_kbps.get()),
                       .zero_copy = g_picture_zero_copy.get(),
                       .layout = g_picture_layout.get(),
                       .hevc = g_picture_hevc.get()};
}

}  // namespace foc::settings
