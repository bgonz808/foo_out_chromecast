// What the video encoder has been producing, kept small and recent: counts and sizes
// by frame type, how hard the encoder is squeezing (quantiser), how far apart
// keyframes are and why each was sent, how long frames take, and the bitrate second
// by second.
//
// Nothing here stores frames or grows: histograms are RollingCounts (the primitive
// the delivery-delay histogram is built on too), the
// timeline and the keyframe log are fixed-size rings. One thread adds; whoever wants
// to show the figures copies the object under its own lock.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "core/rolling_counts.h"
#include "frame_kind.h"

namespace foc::video {

// Why a keyframe was sent. Keyframes are ours to place (no encoder measured inserts
// one at a cut by itself), so every one has a reason.
enum class KeyframeReason : std::uint8_t {
  None,           // not a keyframe
  Start,          // the first frame of a stream
  Interval,       // the backstop: none had been sent for the configured time
  TrackChange,    // a new track begins here
  PictureChange,  // album art or layout changed
  Resume,         // a device may start decoding here after a reconnect, restart or seek
  Fragment,       // the packaging needs each fragment to start on one
  Encoder         // not asked for by us
};

struct FrameRecord {
  FrameKind kind = FrameKind::Unknown;
  KeyframeReason reason = KeyframeReason::None;
  std::uint32_t bytes = 0;
  std::uint32_t quantiser = 0;      // 0 when the encoder did not report one
  std::uint32_t encode_micros = 0;  // from handing the frame over to getting it back
  std::uint32_t draw_micros = 0;    // the visualiser's time for this frame
};

struct FrameBytesScale {
  static constexpr std::array<std::uint32_t, 12> kEdges{0,     256,   1024,  2048,   4096,   8192,
                                                        16384, 32768, 65536, 131072, 262144, 524288};
};
struct QuantiserScale {
  static constexpr std::array<std::uint32_t, 13> kEdges{0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48};
};
struct MicrosScale {
  static constexpr std::array<std::uint32_t, 10> kEdges{0,    250,  500,   1000,  2000,
                                                        4000, 8000, 16000, 33000, 100000};
};
// Seconds between keyframes, in tenths: 0.5 s, 1, 2, 5, 10, 20, 30, 60, 120, 300.
struct KeyframeGapScale {
  static constexpr std::array<std::uint32_t, 11> kEdges{0, 5, 10, 20, 50, 100, 200, 300, 600, 1200, 3000};
};

class VideoStats {
 public:
  static constexpr std::size_t kKinds = 5;  // FrameKind has five values
  static constexpr std::size_t kTimelineSeconds = 120;
  static constexpr std::size_t kKeyframeLog = 8;
  // A frame this small means the picture was effectively still: it cost nothing.
  static constexpr std::uint32_t kNearEmptyBytes = 256;

  struct PerKind {
    std::uint64_t frames = 0;
    std::uint64_t bytes = 0;
    std::uint64_t quantiser_sum = 0;
    std::uint64_t quantiser_frames = 0;
    std::uint32_t largest = 0;

    [[nodiscard]] double mean_bytes() const noexcept {
      return frames == 0 ? 0.0 : static_cast<double>(bytes) / static_cast<double>(frames);
    }
    [[nodiscard]] double mean_quantiser() const noexcept {
      return quantiser_frames == 0
                 ? 0.0
                 : static_cast<double>(quantiser_sum) / static_cast<double>(quantiser_frames);
    }
  };

  struct KeyframeEntry {
    std::uint64_t frame = 0;  // its number in the stream
    KeyframeReason reason = KeyframeReason::None;
    std::uint32_t bytes = 0;
  };

  VideoStats(std::uint32_t frames_per_second, std::uint32_t width, std::uint32_t height) noexcept
      : frames_per_second_(std::max<std::uint32_t>(frames_per_second, 1)),
        pixels_(std::uint64_t{width} * std::uint64_t{height}) {}

  void add(const FrameRecord& frame) noexcept {
    constexpr std::uint64_t kTenthsPerSecond = 10;
    constexpr std::uint32_t kBitsPerByte = 8;
    PerKind& kind = kinds_.at(static_cast<std::size_t>(frame.kind));
    ++kind.frames;
    kind.bytes += frame.bytes;
    kind.largest = std::max(kind.largest, frame.bytes);
    if (frame.quantiser != 0) {
      kind.quantiser_sum += frame.quantiser;
      ++kind.quantiser_frames;
      quantiser_.record(frame.quantiser);
    }
    frame_bytes_.record(frame.bytes);
    encode_time_.record(frame.encode_micros);
    draw_time_.record(frame.draw_micros);
    if (frame.bytes < kNearEmptyBytes) {
      ++near_empty_;
    }

    if (frame.kind == FrameKind::Key) {
      if (seen_keyframe_) {
        const std::uint64_t gap_tenths = ((frames_ - last_keyframe_) * kTenthsPerSecond) / frames_per_second_;
        keyframe_gap_.record(static_cast<std::uint32_t>(std::min<std::uint64_t>(gap_tenths, UINT32_MAX)));
      }
      seen_keyframe_ = true;
      last_keyframe_ = frames_;
      keyframes_.at(keyframe_count_ % kKeyframeLog) =
          KeyframeEntry{.frame = frames_, .reason = frame.reason, .bytes = frame.bytes};
      ++keyframe_count_;
    }

    second_bits_ += std::uint64_t{frame.bytes} * kBitsPerByte;
    ++frames_;
    if (frames_ % frames_per_second_ == 0) {
      constexpr std::uint64_t kBitsPerKilobit = 1000;
      timeline_.at(seconds_ % kTimelineSeconds) = static_cast<std::uint32_t>(second_bits_ / kBitsPerKilobit);
      ++seconds_;
      second_bits_ = 0;
    }
  }

  // Starts a new generation in every histogram; call every few minutes.
  void rotate() noexcept {
    quantiser_.rotate();
    frame_bytes_.rotate();
    encode_time_.rotate();
    draw_time_.rotate();
    keyframe_gap_.rotate();
  }

  [[nodiscard]] PerKind kind(FrameKind which) const noexcept {
    return kinds_.at(static_cast<std::size_t>(which));
  }
  [[nodiscard]] std::uint64_t frames() const noexcept { return frames_; }
  [[nodiscard]] std::uint64_t bytes() const noexcept {
    std::uint64_t total = 0;
    for (const PerKind& one : kinds_) {
      total += one.bytes;
    }
    return total;
  }
  [[nodiscard]] std::uint64_t near_empty_frames() const noexcept { return near_empty_; }

  // Bits spent per pixel per frame, over everything added: how starved the encoder
  // is, whatever the picture size.
  [[nodiscard]] double bits_per_pixel() const noexcept {
    constexpr double kBitsPerByte = 8.0;
    const double pixels = static_cast<double>(pixels_) * static_cast<double>(frames_);
    return pixels <= 0.0 ? 0.0 : (static_cast<double>(bytes()) * kBitsPerByte) / pixels;
  }

  // How much of the bytes keyframes took, 0..1.
  [[nodiscard]] double keyframe_share() const noexcept {
    const std::uint64_t total = bytes();
    return total == 0 ? 0.0 : static_cast<double>(kind(FrameKind::Key).bytes) / static_cast<double>(total);
  }

  // Frames since the last keyframe (or since the start if there has been none).
  [[nodiscard]] std::uint64_t frames_since_keyframe() const noexcept {
    return seen_keyframe_ ? frames_ - last_keyframe_ : frames_;
  }

  // The scale edge below which `fraction` of recent frames fall (0.5 median, 0.99
  // all but the worst hundredth), for each histogram.
  [[nodiscard]] std::uint32_t quantiser_percentile(double fraction) const noexcept {
    return quantiser_.percentile_edge(fraction);
  }
  [[nodiscard]] std::uint32_t frame_bytes_percentile(double fraction) const noexcept {
    return frame_bytes_.percentile_edge(fraction);
  }
  [[nodiscard]] std::uint32_t encode_micros_percentile(double fraction) const noexcept {
    return encode_time_.percentile_edge(fraction);
  }
  [[nodiscard]] std::uint32_t draw_micros_percentile(double fraction) const noexcept {
    return draw_time_.percentile_edge(fraction);
  }
  // The slowest frame in the window, exactly.
  [[nodiscard]] std::uint32_t slowest_encode_micros() const noexcept { return encode_time_.largest(); }
  [[nodiscard]] std::uint32_t slowest_draw_micros() const noexcept { return draw_time_.largest(); }

  [[nodiscard]] auto quantiser_counts() const noexcept { return quantiser_.counts(); }
  [[nodiscard]] auto frame_bytes_counts() const noexcept { return frame_bytes_.counts(); }
  [[nodiscard]] auto encode_time_counts() const noexcept { return encode_time_.counts(); }
  [[nodiscard]] auto draw_time_counts() const noexcept { return draw_time_.counts(); }
  [[nodiscard]] auto keyframe_gap_counts() const noexcept { return keyframe_gap_.counts(); }

  // Whole seconds recorded, and the bitrate of one of the last kTimelineSeconds of
  // them in kbit/s: `ago` 0 is the most recent complete second. 0 if not recorded.
  [[nodiscard]] std::uint64_t seconds() const noexcept { return seconds_; }
  [[nodiscard]] std::uint32_t kbps_seconds_ago(std::size_t ago) const noexcept {
    if (ago >= kTimelineSeconds || ago >= seconds_) {
      return 0;
    }
    return timeline_.at((seconds_ - 1 - ago) % kTimelineSeconds);
  }

  // The most recent keyframes, newest first: `ago` 0 is the latest. An entry with
  // reason None means there is no such keyframe.
  [[nodiscard]] KeyframeEntry keyframe_ago(std::size_t ago) const noexcept {
    if (ago >= kKeyframeLog || ago >= keyframe_count_) {
      return {};
    }
    return keyframes_.at((keyframe_count_ - 1 - ago) % kKeyframeLog);
  }
  [[nodiscard]] std::uint64_t keyframes() const noexcept { return keyframe_count_; }

 private:
  std::uint32_t frames_per_second_;
  std::uint64_t pixels_;
  std::array<PerKind, kKinds> kinds_{};
  RollingCounts<QuantiserScale> quantiser_;
  RollingCounts<FrameBytesScale> frame_bytes_;
  RollingCounts<MicrosScale> encode_time_;
  RollingCounts<MicrosScale> draw_time_;
  RollingCounts<KeyframeGapScale> keyframe_gap_;
  std::array<std::uint32_t, kTimelineSeconds> timeline_{};
  std::array<KeyframeEntry, kKeyframeLog> keyframes_{};
  std::uint64_t frames_ = 0;
  std::uint64_t seconds_ = 0;
  std::uint64_t second_bits_ = 0;
  std::uint64_t near_empty_ = 0;
  std::uint64_t keyframe_count_ = 0;
  std::uint64_t last_keyframe_ = 0;
  bool seen_keyframe_ = false;
};

}  // namespace foc::video
