// Preferences > Playback > Output > Chromecast > Video: a live view of the cast
// picture - what is being made, how fast and how well, what the encoder produces,
// and what reaches the device. Read-only; the picture is switched on and set up from
// the Chromecast preview's right-click menu.
#include <SDK/foobar2000.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "../video/video_board.h"
#include "charts.h"
#include "core/timing/start_timeline.h"
#include "core/video/encode/frame_kind.h"
#include "core/video/encode/keyframe_policy.h"
#include "core/video/host/draw_scale.h"
#include "core/video/stats/video_stats.h"
#include "live_page.h"
#include "page_ids.h"

namespace foc {
namespace {

using video::FrameKind;
using video::KeyframeReason;
using video::VideoStats;

std::string_view reason_name(KeyframeReason reason) {
  return video::keyframe_reason_name(reason);
}

double milliseconds(std::uint32_t micros) {
  constexpr double kMicrosPerMilli = 1000.0;
  return static_cast<double>(micros) / kMicrosPerMilli;
}

// "50%" of `part` in `whole`, or "-" when there is no whole.
Line share(std::uint64_t part, std::uint64_t whole) {
  constexpr double kPercent = 100.0;
  return whole == 0 ? Line("-")
                    : Line("{:.0f}%", (static_cast<double>(part) * kPercent) / static_cast<double>(whole));
}

// The encoder's name without the vendor's decoration.
Line short_name(std::string_view name) {
  constexpr std::array<std::string_view, 3> kNoise{"\xC2\xAE", " Encoder MFT", " MFT"};
  Line shown;
  while (!name.empty()) {
    const auto noise = std::ranges::find_if(kNoise, [name](std::string_view one) { return name.starts_with(one); });
    const std::size_t skip = noise == kNoise.end() ? 0 : noise->size();
    if (skip == 0) {
      shown.add(name.substr(0, 1));
    }
    name.remove_prefix(std::max<std::size_t>(skip, 1));
  }
  return shown;
}

// IDR: a keyframe, where a decoder can start. I: coded on its own too, but later
// frames may still refer to pictures before it, so a decoder cannot start there.
std::string_view kind_label(FrameKind kind) {
  switch (kind) {
    case FrameKind::Key:
      return "IDR";
    case FrameKind::Intra:
      return "I (non-IDR)";
    case FrameKind::Predicted:
      return "P";
    case FrameKind::Bidirectional:
      return "B";
    case FrameKind::Unknown:
      break;
  }
  return "?";
}

std::uint32_t latest(const PictureHistory& series) {
  return series.size() == 0 ? 0U : series.ago(0);
}

constexpr int kSmallChart = 3;  // lines high

// The visualizer drawn smaller than its place (core/video/host/draw_scale.h): at what size,
// since when and why - and where it is switched off. Nothing while it draws its place.
void draw_drawn_size(Canvas& canvas, const VideoStatus& status) {
  if (status.draw_eighths >= video::DrawScale::kWhole && status.draw_why.empty()) {
    return;
  }
  constexpr std::uint32_t kPercent = 100;
  const std::uint32_t percent = status.draw_eighths * kPercent / video::DrawScale::kWhole;
  if (status.draw_why.empty()) {  // (as set)
    canvas.text(say("Visualizer drawn at {}x{} ({} %), scaled up (Codec > Draw size)", status.drawn_width,
                    status.drawn_height, percent),
                true);
    return;
  }
  constexpr std::uint32_t kPerMille = 1000;
  const auto since = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() -
                                                                      status.draw_changed);
  canvas.text(say("Visualizer drawn at {}x{} ({} %){}: {} (drawing {} % of frames), {} s ago (Render > Visualizers)",
                  status.drawn_width, status.drawn_height, percent,
                  status.draw_eighths < video::DrawScale::kWhole ? ", scaled up" : "", status.draw_why,
                  status.draw_drew_permille * kPercent / kPerMille, since.count()),
              true);
}

void draw_making(Canvas& canvas, const VideoStatus& status) {
  constexpr std::uint32_t kBehindFloorMs = 1000;
  constexpr std::uint32_t kWaitFloorMs = 100;
  canvas.heading("Frames per second, last 2 minutes");
  canvas.timeline(status.frames, status.frames_per_second);
  canvas.text(say("made {}   read {}   different {}   repeated {}   repeated overall {}",
                          latest(status.frames), latest(status.pictures), latest(status.distinct),
                          latest(status.repeats), share(status.repeats_total, status.frames_total)),
              true);
  canvas.text(say("visualizer clock: asked {}   held back {}   jumps {}   largest step {:.1f} ms",
                          status.clock.reads, status.clock.held_back, status.clock.jumps,
                          milliseconds(status.clock.largest_step_us)),
              true);
  const GraphicsFigures& graphics = status.graphics;
  canvas.text(say("presents {}  taken {}  on GPU {}  missed {}  unreadable {}  take max {:.1f} ms",
                          graphics.presents, graphics.captured, graphics.shared, graphics.unmatched,
                          graphics.unreadable, milliseconds(graphics.longest_capture_us)),
              true);
  canvas.text(say("failed {} (last {:#x})", graphics.present_failures, graphics.last_failure), true);
  canvas.text(say("asked: min {}  vis {}  cloak {}  top {}  faked {}  occl {}",
                          graphics.iconic_questions, graphics.visible_questions, graphics.cloak_questions,
                          graphics.top_questions, graphics.answers_changed, graphics.occlusion_hidden),
              true);
  // What moves on the device, and the frames held instead of encoded - by why.
  canvas.heading("New frames/s (what moves on the TV)");
  canvas.timeline(status.new_pictures, status.frames_per_second);
  const std::uint32_t moving = latest(status.new_pictures);
  canvas.text(say("now {} of {}{}   longest still {} ms", moving, status.frames_per_second,
                          moving == 0 ? Line() : Line(" (1 in {})", (status.frames_per_second + moving - 1) / moving),
                          latest(status.still_ms)),
              true);
  if (status.stride > 1) {
    canvas.text(say("paced: 1 frame in {} new (encoder not keeping up)", status.stride));
  }
  constexpr double kMillisPerSecond = 1000.0;
  canvas.text(say("ahead of the TV's need: {}   encoder: {}",
                          status.ahead_ms == trace::kNotPlaying
                              ? Line("not playing yet")
                              : Line("{:.1f} s", status.ahead_ms / kMillisPerSecond),
                          status.encoder_pace == 0 ? Line("keeping up")
                                                   : Line("~{}/s (frames wait)", status.encoder_pace)),
              true);
  canvas.text(say("held: unchanged {}   paced {}   encoder busy {}   late {}   heavy {}   passed {}",
                          status.held.unchanged, status.held.paced, status.held.busy, status.held.late,
                          status.held.heavy, status.held.passed),
              true);
  if (!status.suggestion.empty()) {
    canvas.text(status.suggestion);
  }
  canvas.heading("Behind the sound (ms)");
  canvas.timeline(status.behind_ms, kBehindFloorMs);
  canvas.text(say("now {}   catch-up frames {}", latest(status.behind_ms), status.catch_up_total),
              true);
  canvas.heading("Sound waiting for the picture (ms per second)");
  canvas.timeline(status.waited_ms, kWaitFloorMs);
  const video::SendFigures& sent = status.sent;
  canvas.text(
      say("waits {}   total {} ms   longest {} ms", sent.waits, sent.waited_ms, sent.longest_wait_ms),
      true);
}

void draw_sending(Canvas& canvas, const VideoStatus& status) {
  constexpr std::uint64_t kKilo = 1024;
  const video::SendFigures& sent = status.sent;
  canvas.heading("Sent, this stream");
  canvas.text(say("fragments {}   without picture {}   frames {}   left out {}", sent.fragments,
                          sent.fragments_without_video, sent.frames_written, sent.frames_left_out));
  canvas.text(say("queued {}   dropped {}   video {} KB   audio {} KB", status.queued, status.dropped,
                          sent.video_bytes / kKilo, sent.audio_bytes / kKilo),
              true);
  // What it took to keep the picture under its ceiling (quality mode; rate_guard.h): only
  // when it took anything - a picture that fits shows nothing here.
  const video::WeightFigures& weight = status.weight;
  if (weight.episodes != 0) {
    canvas.text(say("too heavy {} times: QP {} now, keyframes {} (coarsest {}), {} frames raised   held for "
                            "weight {} pictures in {} calls for help{}",
                            weight.episodes, weight.quantiser, weight.key_quantiser, weight.highest,
                            weight.frames_raised, weight.held, weight.help_episodes,
                            weight.helping ? " - holding now" : ""),
                !weight.helping);
  }
}

// Microseconds as milliseconds: two decimals below one, one above.
Line ms_text(std::uint32_t micros) {
  constexpr double kMicrosPerMilli = 1000.0;
  constexpr std::uint32_t kOneMilli = 1000;
  return micros < kOneMilli ? Line("{:.2f}", static_cast<double>(micros) / kMicrosPerMilli)
                            : Line("{:.1f}", static_cast<double>(micros) / kMicrosPerMilli);
}

// The axis of a stage's histogram, in ms.
Line stage_axis_label(std::uint32_t lower_edge_us) {
  return lower_edge_us == 0 ? Line() : ms_text(lower_edge_us);
}

// Microseconds that may run to seconds: whole ms below a second, seconds above.
Line age_text(std::uint32_t micros) {
  constexpr std::uint32_t kSecond = 1000000;
  constexpr std::uint32_t kTenMillis = 10000;
  constexpr double kMicrosPerSecond = 1e6;
  constexpr double kMicrosPerMilli = 1000.0;
  if (micros >= kSecond) {
    return say("{:.1f} s", static_cast<double>(micros) / kMicrosPerSecond);
  }
  return micros >= kTenMillis ? Line("{:.0f}", static_cast<double>(micros) / kMicrosPerMilli) : ms_text(micros);
}
Line age_axis_label(std::uint32_t lower_edge_us) {
  return lower_edge_us == 0 ? Line() : age_text(lower_edge_us);
}

// A sync offset (biased, see SyncScale), signed ms: "+" the picture is ahead.
Line sync_text(std::uint32_t biased) {
  constexpr double kMicrosPerMilli = 1000.0;
  const std::int64_t offset = video::SyncScale::unbiased(biased);
  return offset == 0 ? Line("0") : Line("{:+.1f}", static_cast<double>(offset) / kMicrosPerMilli);
}
// The sync axis: whole ms ("-17", "+33"), a second as "1 s".
Line sync_axis_label(std::uint32_t lower_edge) {
  constexpr double kMicrosPerMilli = 1000.0;
  constexpr std::int64_t kSecond = 1000000;
  if (lower_edge == 0) {
    return {};
  }
  const std::int64_t offset = video::SyncScale::unbiased(lower_edge);
  if (offset == 0) {
    return {"0"};
  }
  if (offset == kSecond || offset == -kSecond) {
    return {offset > 0 ? "+1 s" : "-1 s"};
  }
  return say("{:+.0f}", static_cast<double>(offset) / kMicrosPerMilli);
}

// One timing: its histogram with exact marks under the axis, as the Chromecast page shows
// delivery delays. Two sets of values are on it, and it says which is which: the bars
// are the histogram's window (ten to fifteen minutes), the marks min to max are of the
// most recent values alone (about half a minute) - those are the solid part of each bar,
// what is older the faint part. Where the window reaches beyond the recent values, its
// own smallest and largest are marked too ("low", "peak"): a bar outside min to max has
// a mark of its own to answer for it. `axis` writes the axis's edges, `marks` the
// marked values.
template <typename Timing>
void draw_marked(Canvas& canvas, std::string_view title, const Timing& timing, AxisLabel axis, AxisLabel marks) {
  constexpr std::array<double, 5> kFractions{0.0, 0.5, 0.9, 0.99, 1.0};
  constexpr std::array<std::string_view, 5> kNames{"min", "med", "p90", "p99", "max"};
  canvas.heading(say("{} (ms)", title));
  if (timing.kept() == 0) {
    canvas.text("-", true);
    return;
  }
  // (Storage for the marks' words: the markers hold views of them.)
  std::array<Line, kFractions.size() + 2> labels;
  std::array<Canvas::Marker, kFractions.size() + 2> markers{};
  std::size_t marked = 0;
  Line summary;
  const std::uint32_t least = timing.percentile(kFractions.front());
  const std::uint32_t most = timing.percentile(kFractions.back());
  const auto window = timing.counts();
  std::uint64_t in_window = 0;
  for (const std::uint64_t count : window) {
    in_window += count;
  }
  // (Only where it reads differently: "low 0.10" beside "min 0.10" says nothing.)
  labels.at(kFractions.size()) = marks(timing.smallest());
  labels.at(kFractions.size() + 1) = marks(timing.largest());
  const bool lower = in_window != 0 && timing.smallest() < least &&
                     labels.at(kFractions.size()).view() != marks(least).view();
  const bool higher = timing.largest() > most && labels.at(kFractions.size() + 1).view() != marks(most).view();
  if (lower) {
    markers.at(marked++) = {.name = "low", .value_ms = timing.smallest(), .label = labels.at(kFractions.size())};
  }
  for (std::size_t index = 0; index < kFractions.size(); ++index) {
    const std::uint32_t value = timing.percentile(kFractions.at(index));
    labels.at(index) = marks(value);
    markers.at(marked++) = {.name = kNames.at(index), .value_ms = value, .label = labels.at(index)};
    summary.append("{}{} {}", summary.empty() ? "" : "   ", kNames.at(index), labels.at(index));
  }
  if (higher) {
    markers.at(marked++) = {.name = "peak", .value_ms = timing.largest(), .label = labels.at(kFractions.size() + 1)};
  }
  const auto recent = timing.recent_counts();
  canvas.histogram(window, Timing::ScaleType::kEdges, axis, std::span(markers).first(marked), kSmallChart, recent);
  canvas.text(say("{}   (last {})", summary, timing.kept()), true);
  if (lower || higher) {
    canvas.text(say("of all {}:{}{}", in_window,
                            lower ? Line("   low {}", labels.at(kFractions.size())) : Line(),
                            higher ? Line("   peak {}", labels.at(kFractions.size() + 1)) : Line()),
                true);
  }
}

// One stage: its histogram with the exact marks under the axis (the last ~2000
// pictures), as the Chromecast page shows delivery delays.
void draw_stage(Canvas& canvas, std::string_view title, const video::StageDigest& timing) {
  draw_marked(canvas, title, timing, stage_axis_label, ms_text);
}

// How old a new picture is on its way, and how far it is from its place in the stream.
void draw_latency(Canvas& canvas, const VideoStatus& status) {
  draw_marked(canvas, "Picture age when taken", status.age_taken, age_axis_label, age_text);
  draw_marked(canvas, "Picture age out of the encoder", status.age_encoded, age_axis_label, age_text);
  draw_marked(canvas, "Picture age when sent", status.age_sent, age_axis_label, age_text);
  draw_marked(canvas, "Sync: drawn for vs the middle of its frame", status.sync, sync_axis_label, sync_text);
}

void draw_timing(Canvas& canvas, const VideoStatus& status) {
  canvas.text("Charts below: solid bars and min to max are the most recent values.", true);
  canvas.text("Faint bars are earlier (up to 15 min); low and peak are their extremes.", true);
  draw_stage(canvas, "Between the visualizer's pictures", status.between);
  draw_stage(canvas, "Taking a picture, on the visualizer's thread", status.take);
  if (status.compose_take.kept() != 0) {
    draw_stage(canvas, "Layout: taking the picture in", status.compose_take);
    draw_stage(canvas, "Layout: drawing calls", status.compose_draw);
    draw_stage(canvas, "Layout: EndDraw", status.compose_end);
  }
  draw_stage(canvas, "Conversion to NV12", status.convert);
  draw_stage(canvas, "Encoder hand-over", status.encode);
  if (status.encode_give.kept() != 0) {
    constexpr double kMedian = 0.5;
    canvas.text(say("medians: wrapping {}   waiting to be asked {}   giving {}   taking frames {}",
                            ms_text(status.encode_wrap.percentile(kMedian)),
                            ms_text(status.encode_wait.percentile(kMedian)),
                            ms_text(status.encode_give.percentile(kMedian)),
                            ms_text(status.encode_take.percentile(kMedian))),
                true);
  }
}

// A quantiser's axis: every fourth one named (the buckets are by twos).
Line quantiser_axis_label(std::uint32_t lower_edge) {
  constexpr std::uint32_t kEvery = 4;
  return lower_edge % kEvery == 0 ? Line("{}", lower_edge) : Line();
}

// Frame sizes and quantisers, each bar shared among the frame types that are in it (the
// user, 2026-12-01: "should we do IDR/I P B breakdowns? In same histogram? Stacked or
// not?"). One chart, stacked: the types mostly keep to bars of their own - keyframes
// large, predicted frames small - so a colour says at a glance what a bar is, and where
// two types do share one the split says how. These are the histogram's window (the last
// ten to fifteen minutes), as before; the line "Frame types" above has the whole
// stream's totals.
void draw_by_frame_type(Canvas& canvas, const VideoStats& stats) {
  struct Look {
    FrameKind kind = FrameKind::Unknown;
    std::string_view name;
    COLORREF colour = 0;
  };
  constexpr int kHalf = 50;
  constexpr int kFaint = 45;
  const Theme& theme = canvas.theme();
  // From the bottom of a bar up: the many first, the few on top where they are seen.
  const std::array<Look, 5> looks{{{.kind = FrameKind::Predicted, .name = "P", .colour = theme.accent},
                                   {.kind = FrameKind::Bidirectional,
                                    .name = "B",
                                    .colour = blend(theme.accent, theme.background, kFaint)},
                                   {.kind = FrameKind::Intra,
                                    .name = "I",
                                    .colour = blend(theme.text, theme.accent, kHalf)},
                                   {.kind = FrameKind::Key, .name = "IDR", .colour = theme.text},
                                   {.kind = FrameKind::Unknown, .name = "other", .colour = theme.dim}}};
  std::array<decltype(stats.frame_bytes_counts()), looks.size()> sizes{};
  std::array<decltype(stats.quantiser_counts()), looks.size()> quantisers{};
  std::array<Canvas::Series, looks.size()> size_series{};
  std::array<Canvas::Series, looks.size()> quantiser_series{};
  std::array<Canvas::LegendEntry, looks.size()> named{};
  std::size_t names = 0;
  for (std::size_t index = 0; index < looks.size(); ++index) {
    const Look& look = looks.at(index);
    sizes.at(index) = stats.frame_bytes_counts(look.kind);
    quantisers.at(index) = stats.quantiser_counts(look.kind);
    size_series.at(index) = {.counts = sizes.at(index), .colour = look.colour};
    quantiser_series.at(index) = {.counts = quantisers.at(index), .colour = look.colour};
    if (stats.kind(look.kind).frames != 0) {
      named.at(names++) = {.name = look.name, .colour = look.colour};
    }
  }
  canvas.heading("Frame size (bytes), by frame type, last 10 to 15 minutes");
  canvas.legend(std::span(named).first(names));
  canvas.stacked_histogram(size_series, video::FrameBytesScale::kEdges, Canvas::bytes_axis_label, kSmallChart);
  if (stats.quantiser_counts() != decltype(stats.quantiser_counts()){}) {
    canvas.heading("Quantiser (higher is coarser), by frame type");
    canvas.stacked_histogram(quantiser_series, video::QuantiserScale::kEdges, quantiser_axis_label,
                             kSmallChart);
  }
}

void draw_output(Canvas& canvas, const VideoStatus& status) {
  const VideoStats& stats = status.stats;
  constexpr std::uint64_t kBitrateFloor = 1000;
  constexpr double kPerMille = 1000.0;
  constexpr std::uint64_t kWholePerMille = 1000;
  constexpr double kKilo = 1024.0;
  canvas.heading("Bitrate (kbit/s): video, audio on top");
  canvas.stacked(
      static_cast<std::size_t>(std::min<std::uint64_t>(stats.seconds(), VideoStats::kTimelineSeconds)),
      kBitrateFloor, [&stats](std::size_t ago) { return std::uint64_t{stats.kbps_seconds_ago(ago)}; },
      [&stats](std::size_t ago) { return std::uint64_t{stats.audio_kbps_seconds_ago(ago)}; });
  canvas.text(say("video {}   audio {}   peak {}", stats.kbps_seconds_ago(0),
                          stats.audio_kbps_seconds_ago(0), stats.peak_kbps()),
              true);

  canvas.heading("Frame types");
  Line kinds;
  for (const FrameKind kind : {FrameKind::Key, FrameKind::Intra, FrameKind::Predicted,
                               FrameKind::Bidirectional, FrameKind::Unknown}) {
    const VideoStats::PerKind figures = stats.kind(kind);
    if (figures.frames != 0) {
      kinds.append("{}{} {} ({})   avg {:.1f} KB{}", kinds.empty() ? "" : "      ", kind_label(kind), figures.frames,
                   share(figures.frames, stats.frames()), figures.mean_bytes() / kKilo,
                   figures.quantiser_frames == 0 ? Line() : Line("   qp {:.0f}", figures.mean_quantiser()));
    }
  }
  canvas.text(kinds.empty() ? std::string_view("-") : kinds.view());
  canvas.text(
      say("{:.3f} bit/pixel   IDR {} of bytes   {} frames since IDR", stats.bits_per_pixel(),
                  share(static_cast<std::uint64_t>(stats.keyframe_share() * kPerMille), kWholePerMille),
                  stats.frames_since_keyframe()),
      true);
  // Rows in FrameKind's order; the first ("not recognised") never holds anything.
  static constexpr std::array<std::string_view, 5> kKinds{"", "IDR", "I", "P", "B"};
  canvas.heading("Bytes by frame type, per second");
  canvas.heat_map(stats.kind_bytes_over_time(), kKinds, 1);

  draw_by_frame_type(canvas, stats);

  canvas.heading("Keyframe interval (s)");
  canvas.histogram(stats.keyframe_gap_counts(), video::KeyframeGapScale::kEdges, Canvas::tenths_axis_label,
                   {}, kSmallChart);
  static constexpr std::array<std::string_view, video::KeyframeGapScale::kEdges.size()> kGaps{
      "0", "0.5", "1", "2", "5", "10", "20", "30", "60", "120", "300"};
  canvas.heading("Keyframe interval over time (s), 10 s per column");
  canvas.heat_map(stats.keyframe_gaps_over_time(), kGaps);
  // The last keyframes, newest first: when in the stream (m:ss), why, how large.
  constexpr std::uint64_t kSecondsPerMinute = 60;
  constexpr std::uint32_t kBytesPerKilobyte = 1024;
  Line recent;
  for (std::size_t ago = 0; ago < VideoStats::kKeyframeLog; ++ago) {
    const VideoStats::KeyframeEntry entry = stats.keyframe_ago(ago);
    if (entry.reason == KeyframeReason::None) {
      break;
    }
    const std::uint64_t second = entry.frame / stats.frames_per_second();
    recent.append("{}{}:{:02} {} {} KB", recent.empty() ? "" : ",  ", second / kSecondsPerMinute,
                  second % kSecondsPerMinute, reason_name(entry.reason), entry.bytes / kBytesPerKilobyte);
  }
  canvas.text(say("Recent keyframes: {}", recent.empty() ? std::string_view("none yet") : recent.view()), true);
}

int draw(HDC dc, const RECT& client, const VideoStatus& status) {
  constexpr std::size_t kEventsShown = 4;
  const Theme theme = current_theme();
  fill(dc, client, theme.background);
  HGDIOBJ old_font = SelectObject(dc, theme.font);
  Canvas canvas(dc, client, theme);
  canvas.text(say("Picture: {}{}{}", status.state, status.problem.empty() ? "" : " - ", status.problem));
  if (status.encoder.empty() && status.events.empty()) {
    canvas.text(
        "Turn on: Chromecast preview > right-click > choose a visualizer > Send the visualizer's picture",
        true);
    SelectObject(dc, old_font);
    return canvas.height(client);
  }
  // Hardware encoders take pictures as textures (GPU) or from memory.
  const char* kind = "sw";
  if (status.hardware) {
    kind = status.gpu ? "hw, GPU" : "hw";
  }
  canvas.text(
      say("{}  >  {} ({})    {}x{}  {} fps  {} kbit/s", status.visualiser, short_name(status.encoder),
                  kind, status.width, status.height, status.frames_per_second, status.kbps),
      true);
  draw_drawn_size(canvas, status);
  const start_timeline::Snapshot start = start_timeline::snapshot();
  if (start.started) {
    const auto at = [&start](start_timeline::Stage stage) {
      const std::int32_t ms = start.ms.at(static_cast<std::size_t>(stage));
      return ms < 0 ? Line("-") : Line("{}", ms);
    };
    canvas.heading("Start (ms after LOAD)");
    canvas.text(say("request {}  header {}  sound {}  picture {}  drawn {}  playing {}",
                            at(start_timeline::Stage::Request), at(start_timeline::Stage::Header),
                            at(start_timeline::Stage::Sound), at(start_timeline::Stage::Picture),
                            at(start_timeline::Stage::Drawn), at(start_timeline::Stage::Playing)),
                true);
  }
  canvas.heading("Recent events");
  if (status.events.empty()) {
    canvas.text("none", true);
  }
  const std::size_t first = status.events.size() > kEventsShown ? status.events.size() - kEventsShown : 0;
  for (std::size_t index = first; index < status.events.size(); ++index) {
    canvas.text(status.events.at(index));
  }
  draw_making(canvas, status);
  draw_sending(canvas, status);
  draw_timing(canvas, status);
  draw_latency(canvas, status);
  draw_output(canvas, status);
  SelectObject(dc, old_font);
  return canvas.height(client);
}

// The page, with the board's figures kept from one painting to the next (their room reused).
class VideoContent final : public PageContent {
 public:
  int draw(HDC dc, const RECT& area) override {
    VideoBoard::instance().snapshot(status_);
    return foc::draw(dc, area, status_);
  }
  // Painted again only when the board it shows has something new (and asking it so is
  // what tells a pipeline that a page is open: video_board.h).
  [[nodiscard]] std::optional<std::uint64_t> version() override { return VideoBoard::instance().version(); }

 private:
  VideoStatus status_;
};

class VideoPage : public preferences_page_v3 {
 public:
  const char* get_name() override { return "Video"; }
  GUID get_guid() override { return pages::kVideoPage; }
  GUID get_parent_guid() override { return pages::kChromecastPage; }
  preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent,
                                             preferences_page_callback::ptr callback) override {
    return fb2k::service_new<LivePageInstance>(parent, std::make_shared<VideoContent>(), std::move(callback), get_name());
  }
};

preferences_page_factory_t<VideoPage> g_video_page;

}  // namespace
}  // namespace foc
