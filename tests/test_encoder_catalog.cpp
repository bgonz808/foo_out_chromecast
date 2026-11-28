#include <array>
#include <span>
#include <vector>

#include "core/video/encode/encoder_catalog.h"
#include "testing.h"

namespace {

using foc::video::choose_encoder;
using foc::video::Codec;
using foc::video::default_settings;
using foc::video::EncoderInfo;
using foc::video::EncoderSettings;
using foc::video::RateControl;

EncoderInfo encoder(const char* name, Codec codec, bool hardware, bool starts) {
  EncoderInfo info;
  info.name = name;
  info.codec = codec;
  info.hardware = hardware;
  info.starts = starts;
  return info;
}

// HEVC from hardware when the device plays it; otherwise H.264 from hardware.
FOC_TEST(encoder_choice_prefers_hardware_hevc_when_the_device_plays_it) {
  const std::array<EncoderInfo, 3> encoders{encoder("hw hevc", Codec::Hevc, true, true),
                                            encoder("hw h264", Codec::H264, true, true),
                                            encoder("sw h264", Codec::H264, false, true)};
  const EncoderInfo* with_hevc = choose_encoder(encoders, true);
  FOC_CHECK(with_hevc != nullptr && with_hevc->name == "hw hevc");
  const EncoderInfo* without = choose_encoder(encoders, false);
  FOC_CHECK(without != nullptr && without->name == "hw h264");
}

// An encoder that is listed but will not start is passed over.
FOC_TEST(encoder_choice_skips_encoders_that_do_not_start) {
  const std::array<EncoderInfo, 4> encoders{
      encoder("asleep hevc", Codec::Hevc, true, false), encoder("asleep h264", Codec::H264, true, false),
      encoder("hw h264", Codec::H264, true, true), encoder("sw h264", Codec::H264, false, true)};
  const EncoderInfo* chosen = choose_encoder(encoders, true);
  FOC_CHECK(chosen != nullptr && chosen->name == "hw h264");
}

// With no hardware encoder the software H.264 one is the fallback; software HEVC is
// never chosen; with nothing usable there is no choice.
FOC_TEST(encoder_choice_falls_back_to_software_h264_only) {
  const std::array<EncoderInfo, 2> software{encoder("sw hevc", Codec::Hevc, false, true),
                                            encoder("sw h264", Codec::H264, false, true)};
  const EncoderInfo* chosen = choose_encoder(software, true);
  FOC_CHECK(chosen != nullptr && chosen->name == "sw h264");

  const std::array<EncoderInfo, 1> only_software_hevc{encoder("sw hevc", Codec::Hevc, false, true)};
  FOC_CHECK(choose_encoder(only_software_hevc, true) == nullptr);
  FOC_CHECK(choose_encoder(std::span<const EncoderInfo>(), true) == nullptr);
}

// The measured starting points: H.264 constant and above its cliff, HEVC by quality.
FOC_TEST(encoder_defaults_follow_the_measurements) {
  const EncoderSettings h264 = default_settings(encoder("hw h264", Codec::H264, true, true));
  FOC_CHECK(h264.rate_control == RateControl::ConstantBitrate);
  FOC_CHECK(h264.kbps == 8000);
  FOC_CHECK(h264.effort == 50 && h264.keyframe_seconds == 2 && !h264.low_latency);

  const EncoderSettings hevc = default_settings(encoder("hw hevc", Codec::Hevc, true, true));
  FOC_CHECK(hevc.rate_control == RateControl::Quality);
  FOC_CHECK(hevc.quality == 80 && hevc.kbps == 5000);
  FOC_CHECK(hevc.effort == 50 && hevc.keyframe_seconds == 2 && !hevc.low_latency);
}

}  // namespace
