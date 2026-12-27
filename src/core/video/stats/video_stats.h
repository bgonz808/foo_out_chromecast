// What the video encoder has been producing, kept small and recent: counts and sizes
// by frame type, how hard the encoder is squeezing (quantiser), how far apart
// keyframes are and why each was sent, how long frames take, and the bitrate second
// by second.
//
// Nothing here stores frames or grows. Histograms are RollingCounts (the primitive
// the delivery-delay histogram is built on too); the charts over time are
// RollingSeries (video and audio bitrate each second) and RollingGrid (heat maps:
// bytes and frames by frame type each second; keyframe gaps by length every ten
// seconds); the keyframe log is a fixed ring. One thread adds; whoever wants to show
// the figures copies the object under its own lock.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "core/attributes.h"
#include "core/rolling_counts.h"
#include "core/rolling_series.h"
#include "core/video/encode/frame_kind.h"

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

// A frame's size: two buckets to every doubling from a kilobyte up (1k, 1.5k, 2k, 3k,
// 4k, ...), so that a picture's ordinary frames - within a doubling or two of each
// other - spread over several bars and not over two. (One bucket a doubling until
// 0.0.70.) The whole kilobytes that are powers of two are the edges an axis names.
struct FrameBytesScale {
  static constexpr std::array<std::uint32_t, 22> kEdges{
      0,     256,   512,   1024,  1536,  2048,  3072,   4096,   6144,   8192,   12288,
      16384, 24576, 32768, 49152, 65536, 98304, 131072, 196608, 262144, 393216, 524288};
};
// A quantiser: by twos (H.264's and HEVC's run from 0 to 51; a rate control moves a
// picture's by a few steps, which buckets of four hid - until 0.0.70).
struct QuantiserScale {
  static constexpr std::array<std::uint32_t, 26> kEdges{0,  2,  4,  6,  8,  10, 12, 14, 16, 18, 20, 22, 24,
                                                        26, 28, 30, 32, 34, 36, 38, 40, 42, 44, 46, 48, 50};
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
  // The keyframe-gap heat map: one column every ten seconds, ten minutes kept.
  static constexpr std::uint32_t kGapColumnSeconds = 10;
  static constexpr std::size_t kGapColumns = 60;
  using KindGrid = RollingGrid<kKinds, kTimelineSeconds>;
  using GapGrid = RollingGrid<KeyframeGapScale::kEdges.size(), kGapColumns>;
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
      quantiser_by_kind_.at(static_cast<std::size_t>(frame.kind)).record(frame.quantiser);
      second_quantiser_sum_ += frame.quantiser;
      ++second_quantiser_frames_;
      const auto quantiser = static_cast<std::uint8_t>(std::min<std::uint32_t>(frame.quantiser, UINT8_MAX));
      second_quantiser_least_ = std::min(second_quantiser_least_, quantiser);
      second_quantiser_most_ = std::max(second_quantiser_most_, quantiser);
    }
    frame_bytes_.record(frame.bytes);
    frame_bytes_by_kind_.at(static_cast<std::size_t>(frame.kind)).record(frame.bytes);
    encode_time_.record(frame.encode_micros);
    draw_time_.record(frame.draw_micros);
    if (frame.bytes < kNearEmptyBytes) {
      ++near_empty_;
    }

    if (frame.kind == FrameKind::Key) {
      if (seen_keyframe_) {
        const std::uint64_t gap_tenths = ((frames_ - last_keyframe_) * kTenthsPerSecond) / frames_per_second_;
        const auto gap = static_cast<std::uint32_t>(std::min<std::uint64_t>(gap_tenths, UINT32_MAX));
        keyframe_gap_.record(gap);
        gaps_over_time_.add(RollingCounts<KeyframeGapScale>::bucket_of(gap), 1);
      }
      seen_keyframe_ = true;
      last_keyframe_ = frames_;
      keyframes_.at(keyframe_count_ % kKeyframeLog) =
          KeyframeEntry{.frame = frames_, .reason = frame.reason, .bytes = frame.bytes};
      ++keyframe_count_;
    }

    kind_bytes_.add(static_cast<std::size_t>(frame.kind), frame.bytes);
    kind_frames_.add(static_cast<std::size_t>(frame.kind), 1);
    second_bits_ += std::uint64_t{frame.bytes} * kBitsPerByte;
    next_frame();
  }

  // A frame that was not encoded: the picture before it stayed on screen. It costs no
  // bytes, but it is time.
  void hold() noexcept {
    ++held_;
    next_frame();
  }
  [[nodiscard]] std::uint64_t held() const noexcept { return held_; }

 private:
  void next_frame() noexcept {
    ++frames_;
    if (frames_ % frames_per_second_ == 0) {
      // A second of video is complete: every chart over time moves on one step.
      constexpr std::uint64_t kBitsPerKilobit = 1000;
      video_kbps_.push(static_cast<std::uint32_t>(second_bits_ / kBitsPerKilobit));
      audio_kbps_.push(static_cast<std::uint32_t>(audio_second_bits_ / kBitsPerKilobit));
      constexpr std::uint64_t kTenths = 10;
      quantiser_tenths_.push(second_quantiser_frames_ == 0
                                 ? std::uint16_t{0}
                                 : static_cast<std::uint16_t>(
                                       ((second_quantiser_sum_ * kTenths) + (second_quantiser_frames_ / 2)) /
                                       second_quantiser_frames_));
      quantiser_least_.push(second_quantiser_most_ == 0 ? std::uint8_t{0} : second_quantiser_least_);
      quantiser_most_.push(second_quantiser_most_);
      second_quantiser_sum_ = 0;
      second_quantiser_frames_ = 0;
      second_quantiser_least_ = UINT8_MAX;
      second_quantiser_most_ = 0;
      kind_bytes_.advance();
      kind_frames_.advance();
      second_bits_ = 0;
      audio_second_bits_ = 0;
      if (video_kbps_.pushed() % kGapColumnSeconds == 0) {
        gaps_over_time_.advance();
      }
    }
  }

 public:
  // Audio sent alongside: counted into the second of video being filled, so that the
  // two bitrates share a time axis.
  void add_audio(std::uint32_t bytes) noexcept {
    constexpr std::uint32_t kBitsPerByte = 8;
    audio_second_bits_ += std::uint64_t{bytes} * kBitsPerByte;
    audio_bytes_ += bytes;
  }

  // Starts a new generation in every histogram; call every few minutes.
  void rotate() noexcept {
    quantiser_.rotate();
    frame_bytes_.rotate();
    for (auto& of_kind : quantiser_by_kind_) {
      of_kind.rotate();
    }
    for (auto& of_kind : frame_bytes_by_kind_) {
      of_kind.rotate();
    }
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
  // The same two, one frame type's alone (the same window): a keyframe's size and
  // quantiser are not a predicted frame's, and one histogram of all hides which is
  // which. Over all the types they add up to the counts above.
  [[nodiscard]] auto quantiser_counts(FrameKind which) const noexcept {
    return quantiser_by_kind_.at(static_cast<std::size_t>(which)).counts();
  }
  [[nodiscard]] auto frame_bytes_counts(FrameKind which) const noexcept {
    return frame_bytes_by_kind_.at(static_cast<std::size_t>(which)).counts();
  }
  [[nodiscard]] auto encode_time_counts() const noexcept { return encode_time_.counts(); }
  [[nodiscard]] auto draw_time_counts() const noexcept { return draw_time_.counts(); }
  [[nodiscard]] auto keyframe_gap_counts() const noexcept { return keyframe_gap_.counts(); }

  // Whole seconds recorded, and the bitrate of one of the last kTimelineSeconds of
  // them in kbit/s: `ago` 0 is the most recent complete second. 0 if not recorded.
  [[nodiscard]] std::uint64_t seconds() const noexcept { return video_kbps_.pushed(); }
  [[nodiscard]] std::uint32_t kbps_seconds_ago(std::size_t ago) const noexcept {
    return video_kbps_.ago(ago);
  }
  // The mean quantiser of the frames of one of those seconds that reported one, in tenths; 0 if
  // none did (or not recorded).
  [[nodiscard]] std::uint32_t quantiser_tenths_seconds_ago(std::size_t ago) const noexcept {
    return quantiser_tenths_.ago(ago);
  }
  // The finest and the coarsest quantiser of one of those seconds; 0 if none reported one.
  [[nodiscard]] std::uint32_t quantiser_least_seconds_ago(std::size_t ago) const noexcept {
    return quantiser_least_.ago(ago);
  }
  [[nodiscard]] std::uint32_t quantiser_most_seconds_ago(std::size_t ago) const noexcept {
    return quantiser_most_.ago(ago);
  }
  // The same for the audio sent alongside, and the total of audio bytes.
  [[nodiscard]] std::uint32_t audio_kbps_seconds_ago(std::size_t ago) const noexcept {
    return audio_kbps_.ago(ago);
  }
  [[nodiscard]] std::uint64_t audio_bytes() const noexcept { return audio_bytes_; }
  // The highest second among those kept, video and audio together: the top of the
  // bitrate chart.
  [[nodiscard]] std::uint32_t peak_kbps() const noexcept {
    std::uint32_t peak = 0;
    for (std::size_t ago = 0; ago < video_kbps_.size(); ++ago) {
      peak = std::max(peak, video_kbps_.ago(ago) + audio_kbps_.ago(ago));
    }
    return peak;
  }

  // Heat maps. Bytes and frames by frame type, one column a second (rows in
  // FrameKind's order); keyframe gaps by length (rows on KeyframeGapScale), one
  // column every kGapColumnSeconds.
  [[nodiscard]] const KindGrid& kind_bytes_over_time() const noexcept FOC_LIFETIMEBOUND {
    return kind_bytes_;
  }
  [[nodiscard]] const KindGrid& kind_frames_over_time() const noexcept FOC_LIFETIMEBOUND {
    return kind_frames_;
  }
  [[nodiscard]] const GapGrid& keyframe_gaps_over_time() const noexcept FOC_LIFETIMEBOUND {
    return gaps_over_time_;
  }

  // The most recent keyframes, newest first: `ago` 0 is the latest. An entry with
  // reason None means there is no such keyframe.
  [[nodiscard]] std::uint32_t frames_per_second() const noexcept { return frames_per_second_; }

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
  std::array<RollingCounts<QuantiserScale>, kKinds> quantiser_by_kind_{};
  std::array<RollingCounts<FrameBytesScale>, kKinds> frame_bytes_by_kind_{};
  RollingCounts<MicrosScale> encode_time_;
  RollingCounts<MicrosScale> draw_time_;
  RollingCounts<KeyframeGapScale> keyframe_gap_;
  RollingSeries<std::uint32_t, kTimelineSeconds> video_kbps_;
  RollingSeries<std::uint32_t, kTimelineSeconds> audio_kbps_;
  RollingSeries<std::uint16_t, kTimelineSeconds> quantiser_tenths_;
  RollingSeries<std::uint8_t, kTimelineSeconds> quantiser_least_;
  RollingSeries<std::uint8_t, kTimelineSeconds> quantiser_most_;
  KindGrid kind_bytes_;
  KindGrid kind_frames_;
  GapGrid gaps_over_time_;
  std::array<KeyframeEntry, kKeyframeLog> keyframes_{};
  std::uint64_t frames_ = 0;
  std::uint64_t second_bits_ = 0;
  std::uint64_t audio_second_bits_ = 0;
  std::uint64_t second_quantiser_sum_ = 0;
  std::uint64_t audio_bytes_ = 0;
  std::uint64_t near_empty_ = 0;
  std::uint64_t keyframe_count_ = 0;
  std::uint64_t held_ = 0;
  std::uint64_t last_keyframe_ = 0;
  std::uint32_t second_quantiser_frames_ = 0;
  std::uint8_t second_quantiser_least_ = UINT8_MAX;
  std::uint8_t second_quantiser_most_ = 0;
  bool seen_keyframe_ = false;
};

}  // namespace foc::video
