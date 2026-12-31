// Which video encoders this machine has, which one to use, and with what settings.
//
// Everything goes through Windows' own codec stack (Media Foundation): the encoders
// listed are the ones Windows offers, hardware and software.
//
// The defaults come from measurements: the same 1080p60
// frames of a visualiser were encoded with each setting and compared with the
// source. They were taken on one machine, with Intel's encoders and Microsoft's
// software encoder; other hardware starts from the same values until measured.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/video/codec.h"

namespace foc::video {

enum class RateControl : std::uint8_t {
  ConstantBitrate,  // aim for a bitrate
  VariableBitrate,  // a bitrate on average, up to twice it where the picture needs it
  Quality,          // aim for a picture quality and let the bitrate follow
  // A quality, and a bitrate no second is to weigh more than - kept by our own hand
  // (rate_guard.h): the encoder in quality mode, given a quantiser a frame, so both can be
  // moved while the stream runs.
  CappedQuality
};

struct EncoderInfo {
  std::string name;    // as Windows names it
  std::string vendor;  // hardware vendor id ("VEN_8086"); empty for software
  Codec codec = Codec::H264;
  bool hardware = false;
  // Takes frames as Direct3D 11 textures, so a frame need not leave the graphics card.
  bool takes_textures = false;
  // Could be created. An encoder can be listed and still refuse to start (seen with
  // a second graphics card that is asleep).
  bool starts = false;
};

struct EncoderSettings {
  RateControl rate_control = RateControl::ConstantBitrate;
  std::uint32_t kbps = 0;     // target for ConstantBitrate
  std::uint32_t quality = 0;  // 0..100 for Quality
  // Quality against speed, 0..100. Encoders have three real levels (0-32, 33-66,
  // 67-100).
  std::uint32_t effort = 0;
  std::uint32_t keyframe_seconds = 0;
  std::uint32_t references = 0;  // frames a frame may refer to; 0: the encoder's choice
  // What the encoder does at a cut (Windows' eAVEncMPVSceneDetection): 1 an intra picture,
  // 2 a new GOP, 3 a new GOP a decoder can start at; 0: not asked (the encoder's own).
  std::uint32_t scene_detection = 0;
  // The level the stream is told (a level_idc); 0, or one below what the picture needs:
  // the lowest it fits (level_limits.h's level_for). Its ceiling follows it.
  std::uint32_t level = 0;
  // The most kbit/s the stream may carry, whatever the mode; 0: the ceiling of its level
  // (level_limits.h). A device may take less than its level allows, or its network may.
  std::uint32_t ceiling_kbps = 0;
  bool low_latency = false;
};

[[nodiscard]] std::string_view codec_name(Codec codec) noexcept;

// Every H.264 and HEVC encoder Windows offers, hardware first. Each one is created
// briefly to see whether it starts, so this takes a moment: not for a UI thread.
[[nodiscard]] std::vector<EncoderInfo> list_encoders();

// The encoder to use, or nullptr if none starts. HEVC from hardware when the device
// plays HEVC (it needs about 40% less bitrate for the same picture), otherwise H.264
// from hardware, otherwise H.264 in software.
[[nodiscard]] const EncoderInfo* choose_encoder(std::span<const EncoderInfo> encoders,
                                                bool device_plays_hevc) noexcept;

// Settings to start from for 1080p60.
[[nodiscard]] EncoderSettings default_settings(const EncoderInfo& encoder) noexcept;

}  // namespace foc::video
