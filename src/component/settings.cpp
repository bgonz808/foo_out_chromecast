#include "settings.h"

#include <SDK/foobar2000.h>

#include <SDK/advconfig_impl.h>
#include <SDK/configStore.h>

#include <algorithm>
#include <limits>

#include "core/cast_session.h"
#include "core/sound/adaptive_shed.h"
#include "video/video_settings.h"

namespace foc::settings {

// The sound's format: kept under the names its Advanced entries had (until 0.0.88), so what
// was set there carries over. 24 bits unless 16 is chosen: 16-bit sound costs no more in a
// 24-bit FLAC stream (its unused bits are left out), so one depth serves every file exactly.
// Each is read alone where it is used (foobar2000 may ask for the forced rate often).
namespace sound_keys {
constexpr const char* kFlac = "foo_out_chromecast.flac";
constexpr const char* kSixteenBits = "foo_out_chromecast.sixteen_bits";
constexpr const char* kSampleRate = "foo_out_chromecast.sample_rate";
constexpr const char* kAttenuation = "foo_out_chromecast.attenuation_db";
constexpr const char* kRateShed = "foo_out_chromecast.rate_shed";
constexpr const char* kShedDeepest = "foo_out_chromecast.rate_shed_deepest";
constexpr const char* kShedShaped = "foo_out_chromecast.rate_shed_shaped";
constexpr const char* kShedTop = "foo_out_chromecast.rate_shed_top_hz";
constexpr const char* kShedFollows = "foo_out_chromecast.rate_shed_follows";
constexpr const char* kVariableBlocks = "foo_out_chromecast.rate_shed_variable_blocks";
}  // namespace sound_keys

namespace {
unsigned sample_rate_of(std::int64_t stored) noexcept {
  return static_cast<unsigned>(std::clamp<std::int64_t>(stored, 0, kMostSampleRate));
}
std::uint32_t attenuation_of(std::int64_t stored) noexcept {
  return static_cast<std::uint32_t>(std::clamp<std::int64_t>(stored, 0, kMostAttenuationDb));
}
RateShed rate_shed_of(std::int64_t stored, RateShed shipped) noexcept {
  switch (stored) {
    case static_cast<std::int64_t>(RateShed::Off):
      return RateShed::Off;
    case static_cast<std::int64_t>(RateShed::Auto):
      return RateShed::Auto;
    case static_cast<std::int64_t>(RateShed::Force):
      return RateShed::Force;
    default:
      return shipped;
  }
}
static_assert(kShedTops.front() == sound::kShedTopHz, "the page's first top is the shed's own");
std::uint32_t shed_top_of(std::int64_t stored, std::uint32_t shipped) noexcept {
  const auto found = std::ranges::find(kShedTops, stored);
  return found == kShedTops.end() ? shipped : *found;
}
}  // namespace
namespace {

constexpr GUID kBranchGuid = {0x7d612a34, 0xd629, 0x4fbc, {0x8d, 0xc1, 0x46, 0x22, 0xa9, 0x73, 0x71, 0x9a}};
constexpr GUID kHttpPortGuid = {0x27588ab9, 0xc12a, 0x43fe, {0x80, 0x97, 0xbc, 0xe4, 0x85, 0xb6, 0xc6, 0x32}};
constexpr GUID kLeadGuid = {0xb16a5635, 0xa85f, 0x4a2f, {0x90, 0x69, 0x6f, 0x03, 0x14, 0xea, 0xfd, 0xb0}};
constexpr GUID kManualGuid = {0xa3571650, 0xe94e, 0x4283, {0x98, 0x6a, 0x44, 0x61, 0x97, 0xfc, 0x00, 0xa2}};
constexpr GUID kTitleGuid = {0xf87eb3fd, 0x8437, 0x4ef4, {0xb3, 0xfb, 0xe7, 0xca, 0xa4, 0x57, 0x96, 0x19}};
constexpr GUID kArtistGuid = {0x5560e47b, 0xa725, 0x448a, {0xa5, 0xe2, 0xe4, 0xfe, 0xa8, 0xe7, 0x22, 0xaa}};
constexpr GUID kAlbumGuid = {0xa132a10b, 0x4863, 0x4546, {0x9d, 0x42, 0x10, 0x3a, 0xad, 0x0d, 0x9e, 0x9b}};
constexpr GUID kCoverArtGuid = {0xee63b895, 0xf602, 0x49ef, {0x92, 0xc9, 0xf0, 0x25, 0x82, 0xe0, 0x30, 0xa4}};
constexpr GUID kAppIdGuid = {0x3c545941, 0x4c75, 0x416b, {0x91, 0x39, 0x5c, 0x4d, 0x21, 0x7f, 0x27, 0x7a}};
constexpr GUID kAdaptiveLeadGuid = {
    0x04f2f695, 0x0351, 0x4bc7, {0xb8, 0xff, 0xee, 0x70, 0x81, 0x49, 0x8c, 0x94}};
constexpr GUID kResumeGuid = {0x87eedb46, 0x35be, 0x40c7, {0x8b, 0x9a, 0x0b, 0xf0, 0x15, 0xa0, 0xb2, 0x16}};
constexpr GUID kPerTrackGuid = {0x23972972, 0x03cc, 0x42e6, {0xb5, 0x9b, 0xaf, 0x5f, 0x5d, 0x68, 0x2a, 0x78}};
constexpr GUID kSendIntervalGuid = {
    0x62121c48, 0x1eb6, 0x45c8, {0x99, 0xfe, 0xb6, 0x99, 0xbc, 0x66, 0xa4, 0x3e}};
constexpr GUID kDeviceVolumeGuid = {
    0x8ae84cf9, 0xd60e, 0x44de, {0xad, 0x8a, 0x7d, 0x8f, 0x69, 0x43, 0x94, 0xc5}};
constexpr GUID kVolumeLimitGuid = {
    0x3efb8c26, 0x24d7, 0x48dc, {0xaf, 0x3e, 0xf7, 0x83, 0x8e, 0xb7, 0xb7, 0x04}};
constexpr GUID kPositionCheckGuid = {
    0x743e9012, 0x420a, 0x4bed, {0xb1, 0xa9, 0x00, 0x97, 0x71, 0x61, 0xc1, 0xdb}};
constexpr GUID kOnDemandGuid = {0x976bf30c, 0xa5c8, 0x4c32, {0xaf, 0xa2, 0x2d, 0xa3, 0x63, 0xf3, 0xcc, 0x12}};
constexpr GUID kStopAppGuid = {0x274faa45, 0x253d, 0x4fb4, {0x92, 0xfd, 0x44, 0x3d, 0x9b, 0x00, 0x5f, 0xcb}};
constexpr GUID kDebugGuid = {0xdd043e9b, 0xc61d, 0x450d, {0x8a, 0x1b, 0x17, 0xd2, 0x1b, 0xf8, 0xce, 0xcf}};
constexpr GUID kSkipInQueueGuid = {
    0x95398a9e, 0x57fa, 0x4537, {0x82, 0x74, 0xe3, 0x78, 0x1e, 0x65, 0x2b, 0xdc}};

constexpr std::uint64_t kMaxPort = std::numeric_limits<std::uint16_t>::max();
// Deep by default: it is what carries playback through network drops and restarts.
constexpr std::uint64_t kDefaultLeadMs = 20000;
constexpr std::uint64_t kMaxLeadMs = 60000;
constexpr std::uint64_t kMaxVolumePercent = 100;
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
constexpr double kPrioritySendInterval = 2.5;
constexpr double kPriorityPositionCheck = 2.7;
constexpr double kPriorityDeviceVolume = 4;
constexpr double kPriorityVolumeLimit = 4.5;
constexpr double kPriorityStopApp = 5;
constexpr double kPriorityOnDemand = 10.7;
constexpr double kPriorityTitle = 6;
constexpr double kPriorityArtist = 7;
constexpr double kPriorityAlbum = 8;
constexpr double kPriorityCoverArt = 9;
constexpr double kPriorityPerTrack = 10;
constexpr double kPriorityResume = 5.5;
constexpr double kPriorityAdaptiveLead = 2.2;
constexpr double kPriorityAppId = 11;
constexpr double kPriorityDebug = 12;
constexpr double kPrioritySkipInQueue = 10.5;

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
advconfig_integer_factory g_lead("Device buffer (ms, up to 60000; 0 = unlimited)",
                                 "foo_out_chromecast.lead_ms", kLeadGuid, kBranchGuid, kPriorityLead,
                                 kDefaultLeadMs, 0, kMaxLeadMs);
advconfig_integer_factory g_send_interval("Send interval (ms, 10-1000)",
                                          "foo_out_chromecast.send_interval_ms", kSendIntervalGuid,
                                          kBranchGuid, kPrioritySendInterval, kDefaultSendIntervalMs,
                                          kMinSendIntervalMs, kMaxSendIntervalMs);
// On unless switched off (0.0.62): the stream stays exact - the slider does not scale
// its samples - and a change acts at once instead of after the device's buffer.
advconfig_checkbox_factory g_device_volume("Volume slider sets device volume",
                                           "foo_out_chromecast.device_volume", kDeviceVolumeGuid, kBranchGuid,
                                           kPriorityDeviceVolume, true);
advconfig_integer_factory g_volume_limit("Device volume limit (step, 0-100)",
                                         "foo_out_chromecast.device_volume_limit", kVolumeLimitGuid,
                                         kBranchGuid, kPriorityVolumeLimit, kMaxVolumePercent, 0,
                                         kMaxVolumePercent);
advconfig_integer_factory g_position_check("Position check interval (s, 1-300)",
                                           "foo_out_chromecast.position_check_s", kPositionCheckGuid,
                                           kBranchGuid, kPriorityPositionCheck, kDefaultPositionCheckSeconds,
                                           1, kMaxPositionCheckSeconds);
advconfig_checkbox_factory g_stop_app("Close receiver app when playback stops", "foo_out_chromecast.stop_app",
                                      kStopAppGuid, kBranchGuid, kPriorityStopApp, true);
// On unless switched off: each frame is asked of the visualizer and drawn for its own time
// (0.0.59; off: taken as the visualizer draws them, as up to 0.0.58).
advconfig_checkbox_factory g_on_demand("Cast picture: frames on demand",
                                       "foo_out_chromecast.picture_on_demand", kOnDemandGuid, kBranchGuid,
                                       kPriorityOnDemand, true);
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
advconfig_checkbox_factory g_per_track("Update screen on track change (~0.5s silence between tracks)",
                                       "foo_out_chromecast.per_track", kPerTrackGuid, kBranchGuid,
                                       kPriorityPerTrack, false);
advconfig_string_factory g_app_id("Receiver app ID (default CC1AD845)", "foo_out_chromecast.app_id",
                                  kAppIdGuid, kBranchGuid, kPriorityAppId, "CC1AD845");
advconfig_checkbox_factory g_skip_in_queue("Skips stay in the device's queue (faster start; experimental)",
                                           "foo_out_chromecast.skip_in_queue", kSkipInQueueGuid, kBranchGuid,
                                           kPrioritySkipInQueue, false);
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
  return sample_rate_of(fb2k::configStore::get()->getConfigInt(sound_keys::kSampleRate, 0));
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
  return fb2k::configStore::get()->getConfigBool(sound_keys::kFlac, default_sound_format().flac);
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
  return attenuation_of(fb2k::configStore::get()->getConfigInt(sound_keys::kAttenuation, 0));
}

std::uint32_t device_volume_limit() {
  return static_cast<std::uint32_t>(std::min<std::uint64_t>(g_volume_limit.get(), kMaxVolumePercent));
}

void load_delays() {
  auto& store = *fb2k::configStore::get();
  for (std::size_t index = 0; index < delays::kDelays; ++index) {
    const auto delay = static_cast<delays::Delay>(index);
    delays::set(delay, std::chrono::milliseconds(store.getConfigInt(delays::setting_name(delay).c_str(),
                                                                    delays::about(delay).usual.count())));
  }
}

void save_delay(delays::Delay delay, std::chrono::milliseconds value) {
  const std::chrono::milliseconds now = delays::set(delay, value);
  const std::string name = delays::setting_name(delay);
  // At its usual value nothing is stored, so that a later version's usual applies: a
  // stored usual pinned the one before (Reset kept "Picture after a stop" at none when
  // 0.0.98 made it 30 s).
  if (now == delays::about(delay).usual) {
    fb2k::configStore::get()->deleteConfigInt(name.c_str());
  } else {
    fb2k::configStore::get()->setConfigInt(name.c_str(), now.count());
  }
}

bool sixteen_bits() {
  return fb2k::configStore::get()->getConfigBool(sound_keys::kSixteenBits,
                                                 default_sound_format().sixteen_bits);
}

SoundFormat default_sound_format() noexcept {
  return SoundFormat{};
}

SoundFormat sound_format() {
  const fb2k::configStore::ptr store = fb2k::configStore::get();
  const SoundFormat shipped = default_sound_format();
  const auto rate = store->getConfigInt(sound_keys::kSampleRate, shipped.sample_rate);
  const auto attenuation = store->getConfigInt(sound_keys::kAttenuation, shipped.attenuation_db);
  const auto deepest = store->getConfigInt(sound_keys::kShedDeepest, shipped.shed_deepest);
  const std::uint32_t top =
      shed_top_of(store->getConfigInt(sound_keys::kShedTop, shipped.shed_top_hz), shipped.shed_top_hz);
  return SoundFormat{
      .flac = store->getConfigBool(sound_keys::kFlac, shipped.flac),
      .sixteen_bits = store->getConfigBool(sound_keys::kSixteenBits, shipped.sixteen_bits),
      .sample_rate = sample_rate_of(rate),
      .attenuation_db = attenuation_of(attenuation),
      .rate_shed = rate_shed_of(
          store->getConfigInt(sound_keys::kRateShed, static_cast<int>(shipped.rate_shed)), shipped.rate_shed),
      .shed_deepest =
          static_cast<std::uint32_t>(std::clamp<std::int64_t>(deepest, 1, sound::AdaptiveShed::kLevels)),
      .shed_shaped = store->getConfigBool(sound_keys::kShedShaped, shipped.shed_shaped),
      .shed_follows =
          store->getConfigBool(sound_keys::kShedFollows, shipped.shed_follows) && top == kShedTops.front(),
      .shed_top_hz = top,
      .variable_blocks = store->getConfigBool(sound_keys::kVariableBlocks, shipped.variable_blocks)};
}

void save_sound_format(const SoundFormat& format) {
  const fb2k::configStore::ptr store = fb2k::configStore::get();
  store->setConfigBool(sound_keys::kFlac, format.flac);
  store->setConfigBool(sound_keys::kSixteenBits, format.sixteen_bits);
  store->setConfigInt(sound_keys::kSampleRate, format.sample_rate);
  store->setConfigInt(sound_keys::kAttenuation, format.attenuation_db);
  store->setConfigInt(sound_keys::kRateShed, static_cast<int>(format.rate_shed));
  store->setConfigInt(sound_keys::kShedDeepest, format.shed_deepest);
  store->setConfigBool(sound_keys::kShedShaped, format.shed_shaped);
  store->setConfigInt(sound_keys::kShedTop, format.shed_top_hz);
  store->setConfigBool(sound_keys::kShedFollows, format.shed_follows);
  store->setConfigBool(sound_keys::kVariableBlocks, format.variable_blocks);
}

bool picture_on_demand() {
  return g_on_demand.get();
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

// The picture's settings, under the names Advanced kept them by (0.0.50 and before).
namespace picture_keys {
constexpr const char* kHeight = "foo_out_chromecast.picture_height";
constexpr const char* kRate = "foo_out_chromecast.picture_rate";
constexpr const char* kKbps = "foo_out_chromecast.picture_kbps";
constexpr const char* kZeroCopy = "foo_out_chromecast.picture_zero_copy";
constexpr const char* kLayout = "foo_out_chromecast.picture_layout";
constexpr const char* kHevc = "foo_out_chromecast.picture_hevc";
constexpr const char* kTenBit = "foo_out_chromecast.picture_ten_bit";
constexpr const char* kRateControl = "foo_out_chromecast.picture_rate_control";
constexpr const char* kSpeed = "foo_out_chromecast.picture_speed";
constexpr const char* kQuality = "foo_out_chromecast.picture_quality";
constexpr const char* kKeyframeSeconds = "foo_out_chromecast.picture_keyframe_seconds";
constexpr const char* kReferences = "foo_out_chromecast.picture_references";
constexpr const char* kKeyAtCover = "foo_out_chromecast.picture_key_at_cover";
constexpr const char* kLevel = "foo_out_chromecast.picture_level";
constexpr const char* kCeilingKbps = "foo_out_chromecast.picture_ceiling_kbps";  // unlisted; 0: by level
constexpr const char* kDrawSmaller = "foo_out_chromecast.picture_draw_smaller";  // unlisted
constexpr const char* kDrawEighths = "foo_out_chromecast.picture_draw_eighths";
// (The test aid's key from before it was on the Codec page: 1 was the panel.)
constexpr const char* kStatsOverlay = "foo_out_chromecast.video.stats_osd";
}  // namespace picture_keys

std::uint32_t width_for(std::uint32_t height) noexcept {
  constexpr std::uint64_t kWide = 16;
  constexpr std::uint64_t kHigh = 9;
  return static_cast<std::uint32_t>((((std::uint64_t{height} * kWide) / kHigh) + 1) & ~std::uint64_t{1});
}

std::uint32_t effort_of(PictureSpeed speed) noexcept {
  // The encoders' three levels: 0-32, 33-66, 67-100.
  constexpr std::uint32_t kBalanced = 50;
  constexpr std::uint32_t kBetter = 100;
  switch (speed) {
    case PictureSpeed::Faster:
      return 0;
    case PictureSpeed::Balanced:
      return kBalanced;
    case PictureSpeed::Better:
      return kBetter;
  }
  return kBalanced;
}

PictureFormat default_picture_format() {
  constexpr std::uint32_t kHeight = video_settings::kHeight;
  constexpr std::uint32_t kRate = video_settings::kFramesPerSecond;
  constexpr std::uint32_t kKbps = video_settings::kKbps;
  constexpr std::uint32_t kQuality = 80;
  constexpr std::uint32_t kKeyframeSeconds = 2;
  return PictureFormat{.width = width_for(kHeight),
                       .height = kHeight,
                       .frames_per_second = kRate,
                       .kbps = kKbps,
                       .zero_copy = true,
                       .layout = true,
                       .hevc = false,
                       .ten_bit = true,
                       .key_at_cover = true,
                       .draw_eighths = 8,
                       .draw_smaller = false,
                       .rate = PictureRate::Constant,
                       .speed = PictureSpeed::Faster,
                       .quality = kQuality,
                       .keyframe_seconds = kKeyframeSeconds,
                       .references = 0};
}

PictureFormat picture_format() {
  constexpr std::int64_t kLowestPicture = 360;
  constexpr std::int64_t kHighestPicture = 2160;
  constexpr std::int64_t kSlowest = 24;
  constexpr std::int64_t kFastest = 60;
  constexpr std::int64_t kMostKeyframeSeconds = 60;
  const PictureFormat shipped = default_picture_format();
  auto& store = *fb2k::configStore::get();
  const auto number = [&store](const char* key, std::uint32_t otherwise, std::int64_t least,
                               std::int64_t most) {
    return static_cast<std::uint32_t>(
        std::clamp<std::int64_t>(store.getConfigInt(key, otherwise), least, most));
  };
  PictureFormat format;
  format.height = number(picture_keys::kHeight, shipped.height, kLowestPicture, kHighestPicture) & ~1U;
  format.width = width_for(format.height);
  format.frames_per_second = number(picture_keys::kRate, shipped.frames_per_second, kSlowest, kFastest);
  format.kbps = number(picture_keys::kKbps, shipped.kbps, kLeastPictureKbps, kMostPictureKbps);
  format.zero_copy = store.getConfigBool(picture_keys::kZeroCopy, shipped.zero_copy);
  format.layout = store.getConfigBool(picture_keys::kLayout, shipped.layout);
  format.layout_choice = layout::layout_choice();
  format.hevc = store.getConfigBool(picture_keys::kHevc, shipped.hevc);
  format.ten_bit = store.getConfigBool(picture_keys::kTenBit, shipped.ten_bit);
  format.key_at_cover = store.getConfigBool(picture_keys::kKeyAtCover, shipped.key_at_cover);
  format.stats_overlay = static_cast<StatsOverlay>(
      number(picture_keys::kStatsOverlay, static_cast<std::uint32_t>(shipped.stats_overlay), 0,
             static_cast<std::uint32_t>(StatsOverlay::Lines)));
  constexpr std::int64_t kHalfEighths = 4;
  constexpr std::int64_t kWholeEighths = 8;
  format.draw_eighths = number(picture_keys::kDrawEighths, shipped.draw_eighths, kHalfEighths, kWholeEighths);
  format.draw_smaller = store.getConfigBool(picture_keys::kDrawSmaller, shipped.draw_smaller);
  format.rate =
      static_cast<PictureRate>(number(picture_keys::kRateControl, static_cast<std::uint32_t>(shipped.rate), 0,
                                      static_cast<std::int64_t>(PictureRate::CappedQuality)));
  format.speed =
      static_cast<PictureSpeed>(number(picture_keys::kSpeed, static_cast<std::uint32_t>(shipped.speed), 0,
                                       static_cast<std::int64_t>(PictureSpeed::Better)));
  format.quality = number(picture_keys::kQuality, shipped.quality, kLeastQuality, kMostQuality);
  format.keyframe_seconds =
      number(picture_keys::kKeyframeSeconds, shipped.keyframe_seconds, 1, kMostKeyframeSeconds);
  format.references = number(picture_keys::kReferences, shipped.references, 0, kMostReferences);
  constexpr std::int64_t kMostLevelIdc = 255;
  format.level = number(picture_keys::kLevel, shipped.level, 0, kMostLevelIdc);
  constexpr std::int64_t kMostCeilingKbps = 400000;
  format.ceiling_kbps = number(picture_keys::kCeilingKbps, 0, 0, kMostCeilingKbps);
  return format;
}

void save_picture_format(const PictureFormat& format) {
  auto& store = *fb2k::configStore::get();
  store.setConfigInt(picture_keys::kHeight, format.height);
  store.setConfigInt(picture_keys::kRate, format.frames_per_second);
  store.setConfigInt(picture_keys::kKbps, format.kbps);
  store.setConfigBool(picture_keys::kZeroCopy, format.zero_copy);
  store.setConfigBool(picture_keys::kLayout, format.layout);
  store.setConfigBool(picture_keys::kHevc, format.hevc);
  store.setConfigBool(picture_keys::kTenBit, format.ten_bit);
  store.setConfigBool(picture_keys::kKeyAtCover, format.key_at_cover);
  store.setConfigInt(picture_keys::kStatsOverlay, static_cast<std::int64_t>(format.stats_overlay));
  store.setConfigInt(picture_keys::kDrawEighths, format.draw_eighths);
  store.setConfigInt(picture_keys::kRateControl, static_cast<std::int64_t>(format.rate));
  store.setConfigInt(picture_keys::kSpeed, static_cast<std::int64_t>(format.speed));
  store.setConfigInt(picture_keys::kQuality, format.quality);
  store.setConfigInt(picture_keys::kKeyframeSeconds, format.keyframe_seconds);
  store.setConfigInt(picture_keys::kReferences, format.references);
  store.setConfigInt(picture_keys::kLevel, format.level);
}

}  // namespace foc::settings
