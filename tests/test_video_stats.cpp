#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "core/rolling_counts.h"
#include "core/video/encode/frame_kind.h"
#include "core/video/stats/video_stats.h"
#include "testing.h"

namespace {

using foc::video::FrameKind;
using foc::video::FrameRecord;
using foc::video::KeyframeReason;
using foc::video::VideoStats;

FrameRecord frame(FrameKind kind, std::uint32_t bytes, std::uint32_t quantiser = 0,
                  KeyframeReason reason = KeyframeReason::None) {
  FrameRecord record;
  record.kind = kind;
  record.bytes = bytes;
  record.quantiser = quantiser;
  record.reason = reason;
  return record;
}

// Counts, bytes, largest frame and mean quantiser are kept per frame type; a frame
// without a reported quantiser does not pull the mean towards zero.
FOC_TEST(video_stats_keeps_figures_per_frame_type) {
  VideoStats stats(60, 1920, 1080);
  stats.add(frame(FrameKind::Key, 100000, 20, KeyframeReason::Start));
  stats.add(frame(FrameKind::Predicted, 10000, 30));
  stats.add(frame(FrameKind::Predicted, 30000, 40));
  stats.add(frame(FrameKind::Bidirectional, 4000));
  FOC_CHECK(stats.frames() == 4);
  FOC_CHECK(stats.bytes() == 144000);
  FOC_CHECK(stats.kind(FrameKind::Predicted).frames == 2);
  FOC_CHECK(stats.kind(FrameKind::Predicted).bytes == 40000);
  FOC_CHECK(stats.kind(FrameKind::Predicted).largest == 30000);
  FOC_CHECK(stats.kind(FrameKind::Predicted).mean_bytes() == 20000.0);
  FOC_CHECK(stats.kind(FrameKind::Predicted).mean_quantiser() == 35.0);
  FOC_CHECK(stats.kind(FrameKind::Bidirectional).quantiser_frames == 0);
  FOC_CHECK(stats.kind(FrameKind::Bidirectional).mean_quantiser() == 0.0);
  FOC_CHECK(stats.kind(FrameKind::Intra).frames == 0);
  // 100000 of 144000 bytes were the keyframe.
  FOC_CHECK(stats.keyframe_share() > 0.694 && stats.keyframe_share() < 0.695);
  // 144000 bytes * 8 over four frames of 1920x1080.
  FOC_CHECK(stats.bits_per_pixel() > 0.138 && stats.bits_per_pixel() < 0.139);
}

// The time between keyframes goes into a histogram in seconds; the first keyframe
// has no gap before it. The log keeps the latest ones with their reasons.
FOC_TEST(video_stats_records_keyframe_gaps_and_reasons) {
  VideoStats stats(60, 1920, 1080);
  stats.add(frame(FrameKind::Key, 90000, 0, KeyframeReason::Start));
  for (int index = 0; index < 119; ++index) {
    stats.add(frame(FrameKind::Predicted, 9000));
  }
  FOC_CHECK(stats.frames_since_keyframe() == 120);
  stats.add(frame(FrameKind::Key, 80000, 0, KeyframeReason::TrackChange));  // 2.0 s after the first
  for (int index = 0; index < 659; ++index) {
    stats.add(frame(FrameKind::Predicted, 9000));
  }
  stats.add(frame(FrameKind::Key, 70000, 0, KeyframeReason::Interval));  // 11.0 s after the second
  FOC_CHECK(stats.keyframes() == 3);
  FOC_CHECK(stats.frames_since_keyframe() == 1);

  const auto gaps = stats.keyframe_gap_counts();
  // Buckets: <0.5, 0.5, 1, 2, 5, 10, 20, ... seconds.
  FOC_CHECK(gaps.at(3) == 1);  // the 2 s gap
  FOC_CHECK(gaps.at(5) == 1);  // the 11 s gap
  std::uint64_t total = 0;
  for (const std::uint64_t count : gaps) {
    total += count;
  }
  FOC_CHECK(total == 2);

  FOC_CHECK(stats.keyframe_ago(0).reason == KeyframeReason::Interval && stats.keyframe_ago(0).frame == 780);
  FOC_CHECK(stats.keyframe_ago(1).reason == KeyframeReason::TrackChange &&
            stats.keyframe_ago(1).frame == 120);
  FOC_CHECK(stats.keyframe_ago(2).reason == KeyframeReason::Start && stats.keyframe_ago(2).bytes == 90000);
  FOC_CHECK(stats.keyframe_ago(3).reason == KeyframeReason::None);
}

// A bitrate figure is produced for each whole second; only the latest two minutes
// are kept.
FOC_TEST(video_stats_keeps_a_bitrate_timeline) {
  VideoStats stats(4, 640, 360);  // four frames a second keeps the test short
  for (int index = 0; index < 4; ++index) {
    stats.add(frame(FrameKind::Predicted, 1000));  // 32000 bits in this second
  }
  for (int index = 0; index < 4; ++index) {
    stats.add(frame(FrameKind::Predicted, 2500));  // 80000 bits
  }
  stats.add(frame(FrameKind::Predicted, 9999));  // a second not yet complete
  FOC_CHECK(stats.seconds() == 2);
  FOC_CHECK(stats.kbps_seconds_ago(0) == 80);
  FOC_CHECK(stats.kbps_seconds_ago(1) == 32);
  FOC_CHECK(stats.kbps_seconds_ago(2) == 0);

  for (int index = 0; index < 4 * 200; ++index) {
    stats.add(frame(FrameKind::Predicted, 125));  // 4000 bits a second from here on
  }
  FOC_CHECK(stats.seconds() == 202);
  FOC_CHECK(stats.kbps_seconds_ago(VideoStats::kTimelineSeconds - 1) == 4);
  FOC_CHECK(stats.kbps_seconds_ago(VideoStats::kTimelineSeconds) == 0);
}

// Histograms cover a rolling window: after three rotations nothing old is left.
// Near-empty frames are counted, since they mean the picture was still.
FOC_TEST(video_stats_histograms_roll_and_count_still_frames) {
  VideoStats stats(60, 1920, 1080);
  stats.add(frame(FrameKind::Predicted, 100, 13));    // near-empty
  stats.add(frame(FrameKind::Predicted, 20000, 29));  // quantiser bucket 28..31
  stats.add(frame(FrameKind::Predicted, 600000, 51));
  FOC_CHECK(stats.near_empty_frames() == 1);
  using Sizes = foc::RollingCounts<foc::video::FrameBytesScale>;
  using Quantisers = foc::RollingCounts<foc::video::QuantiserScale>;
  const std::size_t twenty_thousand = Sizes::bucket_of(20000);
  const auto sizes = stats.frame_bytes_counts();
  FOC_CHECK(sizes.at(0) == 1);                 // under 256 bytes
  FOC_CHECK(sizes.at(twenty_thousand) == 1);   // 16384..24575
  FOC_CHECK(sizes.at(sizes.size() - 1) == 1);  // 524288 and up
  const auto quantisers = stats.quantiser_counts();
  FOC_CHECK(quantisers.at(Quantisers::bucket_of(13)) == 1 && quantisers.at(Quantisers::bucket_of(29)) == 1 &&
            quantisers.at(quantisers.size() - 1) == 1);

  // Percentiles come back as scale edges; the slowest frame exactly.
  FOC_CHECK(stats.frame_bytes_percentile(0.5) == 16384);
  FOC_CHECK(stats.frame_bytes_percentile(1.0) == 524288);
  FOC_CHECK(stats.quantiser_percentile(0.01) == 12);

  stats.rotate();
  stats.rotate();
  FOC_CHECK(stats.frame_bytes_counts().at(twenty_thousand) == 1);  // still inside the window
  stats.rotate();
  FOC_CHECK(stats.frame_bytes_counts().at(twenty_thousand) == 0);  // and now out of it
  FOC_CHECK(stats.kind(FrameKind::Predicted).frames == 3);         // totals are not windowed
}

// The two scales, as the page's bars need them (0.0.71; the user: "double the frame size
// bin precision and quant precis?"): two buckets to a doubling of a frame's size, the
// powers of two all edges (an axis names those); a quantiser by twos to the top of its
// range.
FOC_TEST(video_stats_scales_are_fine_enough_and_rise) {
  using foc::video::FrameBytesScale;
  using foc::video::QuantiserScale;
  constexpr std::uint32_t kKilobyte = 1024;
  constexpr std::uint32_t kLargestNamed = 512 * kKilobyte;
  for (std::size_t index = 1; index < FrameBytesScale::kEdges.size(); ++index) {
    FOC_CHECK(FrameBytesScale::kEdges.at(index) > FrameBytesScale::kEdges.at(index - 1));
  }
  for (std::uint32_t edge = kKilobyte; edge <= kLargestNamed; edge *= 2) {
    const std::size_t bucket = foc::RollingCounts<FrameBytesScale>::bucket_of(edge);
    FOC_CHECK(FrameBytesScale::kEdges.at(bucket) == edge);  // a power of two begins a bucket
    if (edge < kLargestNamed) {
      // ...and its doubling is two buckets on: one edge lies between, at one and a half.
      FOC_CHECK(FrameBytesScale::kEdges.at(bucket + 1) == edge + (edge / 2));
      FOC_CHECK(FrameBytesScale::kEdges.at(bucket + 2) == edge * 2);
    }
  }
  constexpr std::uint32_t kHighestQuantiser = 51;
  for (std::uint32_t quantiser = 0; quantiser <= kHighestQuantiser; ++quantiser) {
    const std::size_t bucket = foc::RollingCounts<QuantiserScale>::bucket_of(quantiser);
    FOC_CHECK(bucket == quantiser / 2);  // by twos, to the top
  }
}

// One histogram of all frames hides which type is where (the user, 2026-12-01: "should we
// do IDR/I P B breakdowns? In same histogram?"). Each type's own counts: they add up to
// the histogram of all, bucket for bucket; they roll with it; and a type that has no
// frames has no counts.
FOC_TEST(video_stats_counts_each_frame_type_s_sizes_and_quantisers) {
  VideoStats stats(60, 1920, 1080);
  constexpr int kPredicted = 240;
  for (int index = 0; index < kPredicted; ++index) {
    stats.add(frame(FrameKind::Predicted, 9000 + static_cast<std::uint32_t>(index * 40), 22));
  }
  stats.add(frame(FrameKind::Key, 210000, 18));
  stats.add(frame(FrameKind::Key, 190000, 19));
  stats.add(frame(FrameKind::Intra, 150000, 20));
  stats.add(frame(FrameKind::Bidirectional, 3000, 0));  // no quantiser told: sizes only

  constexpr std::array<FrameKind, 5> kKinds{FrameKind::Unknown, FrameKind::Key, FrameKind::Intra,
                                            FrameKind::Predicted, FrameKind::Bidirectional};
  const auto sizes = stats.frame_bytes_counts();
  const auto quantisers = stats.quantiser_counts();
  for (std::size_t bucket = 0; bucket < sizes.size(); ++bucket) {
    std::uint64_t sum = 0;
    for (const FrameKind kind : kKinds) {
      sum += stats.frame_bytes_counts(kind).at(bucket);
    }
    FOC_CHECK(sum == sizes.at(bucket));
  }
  for (std::size_t bucket = 0; bucket < quantisers.size(); ++bucket) {
    std::uint64_t sum = 0;
    for (const FrameKind kind : kKinds) {
      sum += stats.quantiser_counts(kind).at(bucket);
    }
    FOC_CHECK(sum == quantisers.at(bucket));
  }
  using Sizes = foc::RollingCounts<foc::video::FrameBytesScale>;
  using Quantisers = foc::RollingCounts<foc::video::QuantiserScale>;
  // The keyframes are where keyframes are, and nowhere else.
  const auto keys = stats.frame_bytes_counts(FrameKind::Key);
  FOC_CHECK(keys.at(Sizes::bucket_of(210000)) == 1 && keys.at(Sizes::bucket_of(190000)) == 1);
  FOC_CHECK(stats.frame_bytes_counts(FrameKind::Predicted).at(Sizes::bucket_of(210000)) == 0);
  FOC_CHECK(stats.quantiser_counts(FrameKind::Key).at(Quantisers::bucket_of(18)) ==
            2);  // 18 and 19: one bucket
  FOC_CHECK(stats.quantiser_counts(FrameKind::Predicted).at(Quantisers::bucket_of(22)) == kPredicted);
  FOC_CHECK(stats.frame_bytes_counts(FrameKind::Bidirectional).at(Sizes::bucket_of(3000)) == 1);
  const auto b_quantisers = stats.quantiser_counts(FrameKind::Bidirectional);
  FOC_CHECK(std::ranges::all_of(b_quantisers, [](std::uint64_t count) { return count == 0; }));
  const auto unknown = stats.frame_bytes_counts(FrameKind::Unknown);
  FOC_CHECK(std::ranges::all_of(unknown, [](std::uint64_t count) { return count == 0; }));

  // They forget with the histogram of all.
  for (std::size_t generation = 0; generation < Sizes::kGenerations; ++generation) {
    stats.rotate();
  }
  for (const FrameKind kind : kKinds) {
    const auto of_kind = stats.frame_bytes_counts(kind);
    FOC_CHECK(std::ranges::all_of(of_kind, [](std::uint64_t count) { return count == 0; }));
  }
}

// Audio counted alongside shares the video's seconds, and the chart's top covers both.
// Each whole second also keeps its frames' mean quantiser, in tenths, of those that reported one, and
// their finest and coarsest.
FOC_TEST(video_stats_keeps_a_quantiser_timeline) {
  VideoStats stats(4, 640, 360);
  for (const std::uint32_t quantiser : {20U, 30U, 25U, 0U}) {  // the last reported none
    stats.add(frame(FrameKind::Predicted, 1000, quantiser));
  }
  for (int index = 0; index < 4; ++index) {
    stats.add(frame(FrameKind::Predicted, 1000));  // a second without one
  }
  FOC_CHECK(stats.quantiser_tenths_seconds_ago(1) == 250);
  FOC_CHECK(stats.quantiser_least_seconds_ago(1) == 20);  // (the frame without one is not the finest)
  FOC_CHECK(stats.quantiser_most_seconds_ago(1) == 30);
  FOC_CHECK(stats.quantiser_tenths_seconds_ago(0) == 0);
  FOC_CHECK(stats.quantiser_least_seconds_ago(0) == 0);
  FOC_CHECK(stats.quantiser_most_seconds_ago(0) == 0);
  stats.add(frame(FrameKind::Predicted, 1000, 31));
  stats.add(frame(FrameKind::Predicted, 1000, 32));
  stats.hold();
  stats.hold();  // (held frames count toward the second, but have no quantiser)
  FOC_CHECK(stats.quantiser_tenths_seconds_ago(0) == 315);
}

FOC_TEST(video_stats_keeps_audio_bitrate_beside_video) {
  VideoStats stats(4, 640, 360);
  stats.add_audio(500);  // 4000 bits in the first second
  for (int index = 0; index < 4; ++index) {
    stats.add(frame(FrameKind::Predicted, 1000));  // 32000 bits
  }
  stats.add_audio(1000);
  stats.add_audio(1000);  // 16000 bits in the second
  for (int index = 0; index < 4; ++index) {
    stats.add(frame(FrameKind::Predicted, 250));  // 8000 bits
  }
  stats.add_audio(9999);  // a second not yet complete
  FOC_CHECK(stats.audio_kbps_seconds_ago(0) == 16 && stats.audio_kbps_seconds_ago(1) == 4);
  FOC_CHECK(stats.kbps_seconds_ago(0) == 8 && stats.kbps_seconds_ago(1) == 32);
  FOC_CHECK(stats.peak_kbps() == 36);  // the first second: 32 video + 4 audio
  FOC_CHECK(stats.audio_bytes() == 500 + 2000 + 9999);
}

// Each second gets a column of bytes and frames by frame type.
FOC_TEST(video_stats_keeps_frame_types_over_time) {
  VideoStats stats(4, 640, 360);
  stats.add(frame(FrameKind::Key, 9000, 0, KeyframeReason::Start));
  stats.add(frame(FrameKind::Bidirectional, 100));
  stats.add(frame(FrameKind::Bidirectional, 300));
  stats.add(frame(FrameKind::Predicted, 1000));
  for (int index = 0; index < 4; ++index) {
    stats.add(frame(FrameKind::Predicted, 500));
  }
  const auto key = static_cast<std::size_t>(FrameKind::Key);
  const auto predicted = static_cast<std::size_t>(FrameKind::Predicted);
  const auto both_ways = static_cast<std::size_t>(FrameKind::Bidirectional);
  const auto& bytes = stats.kind_bytes_over_time();
  const auto& frames = stats.kind_frames_over_time();
  FOC_CHECK(bytes.columns() == 2 && frames.columns() == 2);
  FOC_CHECK(bytes.ago(1).at(key) == 9000 && bytes.ago(1).at(both_ways) == 400 &&
            bytes.ago(1).at(predicted) == 1000);
  FOC_CHECK(frames.ago(1).at(key) == 1 && frames.ago(1).at(both_ways) == 2 &&
            frames.ago(1).at(predicted) == 1);
  FOC_CHECK(bytes.ago(0).at(key) == 0 && bytes.ago(0).at(predicted) == 2000 &&
            frames.ago(0).at(predicted) == 4);
  FOC_CHECK(bytes.largest() == 9000);
}

// Keyframe gaps are also kept by when they happened: a column every ten seconds,
// its rows the same lengths as the histogram's.
FOC_TEST(video_stats_keeps_keyframe_gaps_over_time) {
  VideoStats stats(2, 640, 360);  // two frames a second
  // Keyframes every second for ten seconds, then every five seconds for ten.
  for (int index = 0; index < 20; ++index) {
    stats.add(
        frame(index % 2 == 0 ? FrameKind::Key : FrameKind::Predicted, 100, 0, KeyframeReason::Interval));
  }
  for (int index = 0; index < 20; ++index) {
    stats.add(
        frame(index % 10 == 0 ? FrameKind::Key : FrameKind::Predicted, 100, 0, KeyframeReason::Interval));
  }
  const auto& gaps = stats.keyframe_gaps_over_time();
  FOC_CHECK(gaps.columns() == 2);
  // Rows: 0 s, 0.5 s, 1 s, 2 s, 5 s, ... The first ten seconds hold nine gaps of 1 s.
  FOC_CHECK(gaps.ago(1).at(2) == 9 && gaps.ago(1).at(4) == 0);
  // The next ten: one more gap of 1 s (to the keyframe that opens them), then one of 5 s.
  FOC_CHECK(gaps.ago(0).at(2) == 1 && gaps.ago(0).at(4) == 1);
}

}  // namespace
