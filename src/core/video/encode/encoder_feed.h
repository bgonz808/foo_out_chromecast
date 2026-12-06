// Gives pictures to the encoder on a thread of its own. Handing a picture over is the
// one long step of a frame that is not ours to shorten - the encoder builds and submits
// the frame on the calling thread, and first makes that thread wait until it wants a
// picture (measured: 0.3-2 ms busy, and up to 12 ms waiting at 2160p) - so whoever makes
// the pictures hands them to this thread and goes on with the next one meanwhile.
//
// One picture ahead at most: give() waits only while the picture before it has not yet
// been taken by this thread. The thread runs just below normal priority: making a
// picture must never take a processor from the player's own user interface.
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "core/attributes.h"
#include "core/sync.h"
#include "core/video/encode/video_encoder.h"

namespace foc::video {

class EncoderFeed {
 public:
  // `encoder`: started, and from now on used by this thread only (until this is
  // destroyed). `on_output` is called on this thread whenever there is something to
  // take(): frames, or a failure. `frame_time`: how long a frame lasts (frames that come
  // out after the last picture was given are looked for that often, a few times).
  EncoderFeed(VideoEncoder& encoder FOC_LIFETIMEBOUND, std::chrono::microseconds frame_time,
              std::function<void()> on_output FOC_LIFETIMEBOUND);
  // Gives what was handed over, then ends the thread. The encoder is the caller's again.
  ~EncoderFeed();
  // Gives the picture still waiting, if any, and ends the thread: the encoder is the
  // caller's again, and what came out last can still be taken (take()).
  void stop() FOC_EXCLUDES(mutex_);
  EncoderFeed(const EncoderFeed&) = delete;
  EncoderFeed& operator=(const EncoderFeed&) = delete;
  EncoderFeed(EncoderFeed&&) = delete;
  EncoderFeed& operator=(EncoderFeed&&) = delete;

  // Hands over the next picture: an NV12 texture on the encoder's card (left alone until
  // its frame has come out), or NV12 bytes (copied: the caller's stay as they are).
  // `key` asks for a keyframe. Returns once the picture before it has been taken by the
  // thread. False if the encoder has failed.
  // `quantiser`: the QP to encode it at (VideoEncoder::set_frame_quantiser); 0: the
  // encoder's own.
  [[nodiscard]] bool give(ID3D11Texture2D& nv12, bool key, std::uint32_t quantiser = 0) FOC_EXCLUDES(mutex_);
  [[nodiscard]] bool give(std::span<const std::byte> nv12, bool key, std::uint32_t quantiser = 0)
      FOC_EXCLUDES(mutex_);

  // Whether the picture handed over last is still waiting for the thread to take it -
  // the encoder busy with the one before: give() would wait now.
  [[nodiscard]] bool busy() const FOC_EXCLUDES(mutex_);

  // What a picture takes the encoder while pictures wait for it (microseconds, smoothed):
  // the time between two pictures taken, the second already waiting as the first was
  // done. 0 while none has waited for 2 s: the encoder keeps up (what the pictures ask is
  // all it is asked; what it could do more is not known). Any thread.
  [[nodiscard]] std::uint32_t pace_us() const noexcept { return pace_us_.load(std::memory_order_relaxed); }

  // What has come out since the last call: the frames, in order (appended), and the
  // hand-over of each picture the encoder has taken since (appended).
  void take(std::vector<EncodedFrame>& frames, std::vector<HandOver>& hand_overs) FOC_EXCLUDES(mutex_);
  [[nodiscard]] bool failed() const FOC_EXCLUDES(mutex_);
  [[nodiscard]] std::string problem() const FOC_EXCLUDES(mutex_);

 private:
  struct Picture {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;  // or
    std::vector<std::byte> bytes;
    std::uint32_t quantiser = 0;
    bool key = false;
  };
  [[nodiscard]] bool hand(Picture& picture) FOC_EXCLUDES(mutex_);
  void run() FOC_EXCLUDES(mutex_);
  void put_out(std::vector<EncodedFrame>& frames, bool taken) FOC_EXCLUDES(mutex_);
  void note_take(bool was_waiting) noexcept;  // (pace_us; this thread only)

  VideoEncoder& encoder_;  // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): lent for its lifetime
  std::chrono::microseconds frame_time_;
  std::chrono::steady_clock::time_point last_take_;    // (note_take; this thread only)
  std::chrono::steady_clock::time_point last_waited_;  // a picture last waited for the encoder
  std::function<void()> on_output_;
  mutable Mutex mutex_;
  CondVar changed_;  // a picture was handed over, or taken by the thread; or it is to stop
  Picture waiting_ FOC_GUARDED_BY(mutex_);
  bool has_waiting_ FOC_GUARDED_BY(mutex_) = false;
  std::vector<std::byte> spare_ FOC_GUARDED_BY(mutex_);  // a buffer back from the encoder
  std::vector<EncodedFrame> frames_ FOC_GUARDED_BY(mutex_);
  std::vector<HandOver> hand_overs_ FOC_GUARDED_BY(mutex_);
  std::atomic<std::uint32_t> pace_us_{0};
  bool failed_ FOC_GUARDED_BY(mutex_) = false;
  std::string problem_ FOC_GUARDED_BY(mutex_);
  bool stopping_ FOC_GUARDED_BY(mutex_) = false;
  std::thread thread_;  // last: it uses everything above
};

}  // namespace foc::video
