// An H.264 encoder from Windows' own codec stack (Media Foundation), driven directly:
// pictures in, encoded frames out, one call at a time.
//
// It is driven directly, not through Windows' file writer, for two reasons: the
// encoder's settings must be made before its output format is (some are ignored
// otherwise), and the frames are wanted as they are, for our own packaging.
//
// A hardware encoder is used when one starts; otherwise Microsoft's software one.
// Pictures are given as NV12 (see nv12.h): from main memory, or - with a hardware
// encoder on its own graphics device - as textures already on that card.
//
// All calls must come from one thread: the one that called start().
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/attributes.h"
#include "core/memory/byte_ring.h"
#include "encoder_catalog.h"

// Direct3D's, declared here so that this header needs none of Windows'.
// NOLINTBEGIN(cppcoreguidelines-virtual-class-destructor): COM interfaces, declared only
struct ID3D11Device;
struct ID3D11Texture2D;
// NOLINTEND(cppcoreguidelines-virtual-class-destructor)

namespace foc::video {

// One picture's hand-over to the encoder, in its steps (microseconds): wrapping it for
// Media Foundation, waiting for the encoder to ask for it, giving it (ProcessInput), and
// taking the frames that were ready.
struct HandOver {
  std::uint32_t wrap_us = 0;
  std::uint32_t wait_us = 0;
  std::uint32_t give_us = 0;
  std::uint32_t give_kcycles = 0;  // the calling thread's own work while giving (thousands of cycles)
  std::uint32_t take_us = 0;
};

struct EncodedFrame {
  RingBytes bytes;              // one frame, its units separated by start codes
  std::uint64_t number = 0;     // which picture this is, counting from 0
  bool key = false;             // a decoder can start here
  std::uint32_t quantiser = 0;  // how hard it was squeezed (0 if the encoder does not say)
  bool after_loss = false;      // frames before it were lost on the way (see VideoFrames)
  // When the visualizer finished the picture it shows, if it is a new one (not a picture
  // given again for a keyframe): its age is measured on the way (latency).
  std::chrono::steady_clock::time_point finished;
};

// One encoder setting as it was asked for and as the encoder took it: what this PC's
// encoder honours (for the Video page and tests).
struct SettingNote {
  std::string_view name;  // fixed text
  std::uint32_t wanted = 0;
  bool accepted = false;  // the encoder said yes when it was set
  // Read back once the formats were set (an encoder may change its settings then);
  // none if the encoder would not say.
  std::optional<std::uint32_t> now;
};

class VideoEncoder {
 public:
  struct Setup {
    std::uint32_t width = 0;  // both even
    std::uint32_t height = 0;
    std::uint32_t frames_per_second = 0;
    EncoderSettings settings;    // ConstantBitrate with kbps; effort; keyframe_seconds; low_latency
    bool allow_hardware = true;  // false: the software encoder only
    Codec codec = Codec::H264;   // HEVC: hardware only (none in software is offered)
    // HEVC only: Ten, Main10 from P010 pictures (as textures only: on_gpu, the graphics card's
    // conversion). An encoder that will not is passed over, as for a codec it lacks.
    Depth depth = Depth::Eight;
    // A hardware encoder takes its pictures as textures on its own graphics device
    // (see gpu()), so that pictures on the graphics card need not come back to memory.
    bool on_gpu = false;
    // The software encoder at its fastest whatever effort is asked (a cast's: measured on
    // Windows' H.264 one at 1080p60 and 2160p60, the middle level cost half as much time again
    // for no better a picture, and the top level twice to four times for a little).
    bool software_fastest = false;
    // HEVC from Windows' software encoder when no hardware one starts. For measuring: a cast
    // never asks (far slower than software H.264).
    bool software_hevc = false;
    // Of the hardware encoders, those of this vendor are tried first ("VEN_10DE": NVIDIA,
    // "VEN_8086": Intel, "VEN_1002": AMD); empty: in Windows' order of graphics cards.
    std::string prefer_vendor;
    // Where each frame's bytes are put: one after another in a ring, let go as the
    // frames are sent or dropped (see ByteRing). None: memory of its own a frame.
    std::shared_ptr<ByteRing> ring;
    // The encoder's graphics device's priority on its card among all work there (-7 to 7;
    // 0: as Windows gives it). For measuring.
    int gpu_priority = 0;
    // The encoder's worker threads (0: as it chooses). For measuring.
    std::uint32_t worker_threads = 0;
  };

  VideoEncoder();
  ~VideoEncoder();
  VideoEncoder(const VideoEncoder&) = delete;
  VideoEncoder& operator=(const VideoEncoder&) = delete;
  VideoEncoder(VideoEncoder&&) = delete;
  VideoEncoder& operator=(VideoEncoder&&) = delete;

  // Finds and configures an encoder. False if none could be started: problem() says why.
  [[nodiscard]] bool start(const Setup& setup);
  [[nodiscard]] const std::string& problem() const noexcept FOC_LIFETIMEBOUND;
  // The encoder in use, as Windows names it, and whether it is a hardware one.
  [[nodiscard]] const std::string& name() const noexcept FOC_LIFETIMEBOUND;
  [[nodiscard]] bool hardware() const noexcept;
  // Pictures go to the encoder as textures on its graphics device (asked for, and the
  // encoder took the device).
  [[nodiscard]] bool gpu() const noexcept;
  // How setting up the graphics device went (for the Video page and tests).
  [[nodiscard]] const std::string& gpu_note() const noexcept FOC_LIFETIMEBOUND;
  // The settings asked for, in the order they were given, and what became of each.
  [[nodiscard]] std::span<const SettingNote> settings_taken() const noexcept FOC_LIFETIMEBOUND;
  // The encoders tried before the one in use (or before giving up), each with why it
  // was passed over: "NVIDIA HEVC Encoder MFT could not be created (0x...)".
  [[nodiscard]] std::span<const std::string> passed_over() const noexcept FOC_LIFETIMEBOUND;

  // Changes how the running encoder spends its bits: rate control, bitrate, quality,
  // speed and keyframe interval (the rest of `settings` would change the stream's shape
  // and is left as it is). Ask for a keyframe with the next picture after this. False if
  // the encoder refused any of it; settings_taken() then says what.
  [[nodiscard]] bool retune(const EncoderSettings& settings);
  // The quantiser for the pictures given from now on (0: the encoder's own again). Only
  // in quality mode, where an encoder that honours it encodes each picture at that QP:
  // our own rate control, frame by frame, with no restart and no change to the stream's
  // parameter sets. Told to the encoder as a setting when it changes (False if it
  // refused that) and on every picture as the picture's own (Chromium does both: which
  // an encoder heeds is its own affair - tests/test_encoder_qp.cpp measures it).
  [[nodiscard]] bool set_frame_quantiser(std::uint32_t qp);
  // The encoder's graphics device and the card it is on (while gpu()): pictures made
  // there can be encoded without leaving it.
  [[nodiscard]] ID3D11Device* device() const noexcept;
  [[nodiscard]] std::optional<std::uint64_t> card() const noexcept;  // see card_id()
  // What Windows answered when the device's priority was set (Setup::gpu_priority); none
  // if it was not.
  [[nodiscard]] std::optional<std::int32_t> gpu_priority_result() const noexcept;

  // Gives the encoder the next picture (NV12, nv12_bytes() long). `key` asks for this
  // one to be a keyframe. Frames that are ready are appended to `out`: possibly none,
  // possibly several, each for an earlier picture or this one. False if the encoder
  // failed; it must then be started again.
  [[nodiscard]] bool encode(std::span<const std::byte> nv12, bool key, std::vector<EncodedFrame>& out);
  // The same for a picture already on the encoder's card (while gpu()): an NV12 texture
  // of device(), the size started with, left alone until the frame for it comes out.
  [[nodiscard]] bool encode(ID3D11Texture2D& nv12, bool key, std::vector<EncodedFrame>& out);

  // The last encode()'s hand-over, step by step.
  [[nodiscard]] HandOver last_hand_over() const noexcept;
  // Pictures given from memory that got a buffer of their own because the pool of them
  // had none free (a steady encode: none).
  [[nodiscard]] std::uint64_t unpooled() const noexcept;

  // Frames the encoder has finished since, without waiting and without a new picture;
  // appended to `out`.
  void collect(std::vector<EncodedFrame>& out);

  // Has the encoder finish the pictures it still holds; they are appended to `out`.
  void finish(std::vector<EncodedFrame>& out);

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

// The cards (card_id) with a hardware encoder for `codec`, in Windows' order, and whether
// Windows' own software encoder takes it (H.264). Listed, not started: milliseconds.
struct EncoderCards {
  std::array<std::uint64_t, 4> cards{};
  std::uint8_t count = 0;
  bool software = false;
};
[[nodiscard]] EncoderCards encoder_cards(Codec codec);

// How long a shut-down encoder is kept before its last release (NVIDIA's encoder leaves work
// queued that does not hold it: see video_encoder.cpp, "An encoder's rest"), and the default.
inline constexpr std::chrono::milliseconds kEncoderRest{1000};
// (For tests and measuring.)
void set_encoder_rest(std::chrono::milliseconds rest);
// At the player's exit: those still resting rest out their time (at most kEncoderRest), then
// are let go; none is kept after.
void let_resting_encoders_go();

// Whether the hardware encoder for `codec` on `card` refused to be created in this process:
// then it is not tried again (each try cost ~190 ms - NVIDIA's on a laptop with two cards,
// in a process Windows runs on the other card, 2026-12-04: tools/encoder_probe.cpp). A card
// re-enabled or given a driver has another card_id; a new process tries again.
[[nodiscard]] bool encoder_refused(std::uint64_t card, Codec codec);

}  // namespace foc::video
