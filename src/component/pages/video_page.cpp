// Preferences > Playback > Output > Chromecast > Video: a live view of the cast
// picture - what is being made, how fast and how well, what the encoder produces,
// and what reaches the device. Read-only; the picture is switched on and set up from
// the Chromecast preview's right-click menu.
#include <SDK/foobar2000.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "../video/video_board.h"
#include "charts.h"
#include "core/timing/start_timeline.h"
#include "core/video/encode/frame_kind.h"
#include "core/video/stats/video_stats.h"
#include "live_page.h"
#include "page_ids.h"

namespace foc {
namespace {

using video::FrameKind;
using video::KeyframeReason;
using video::VideoStats;

std::string_view reason_name(KeyframeReason reason) {
  switch (reason) {
    case KeyframeReason::Start:
      return "start of a stream";
    case KeyframeReason::Interval:
      return "interval";
    case KeyframeReason::TrackChange:
      return "track change";
    case KeyframeReason::PictureChange:
      return "picture change";
    case KeyframeReason::Resume:
      return "resume";
    case KeyframeReason::Fragment:
      return "fragment";
    case KeyframeReason::Encoder:
      return "encoder's own";
    case KeyframeReason::None:
      break;
  }
  return "-";
}

double milliseconds(std::uint32_t micros) {
  constexpr double kMicrosPerMilli = 1000.0;
  return static_cast<double>(micros) / kMicrosPerMilli;
}

// "50%" of `part` in `whole`, or "-" when there is no whole.
std::string share(std::uint64_t part, std::uint64_t whole) {
  constexpr double kPercent = 100.0;
  return whole == 0
             ? std::string("-")
             : std::format("{:.0f}%", (static_cast<double>(part) * kPercent) / static_cast<double>(whole));
}

// The encoder's name without the vendor's decoration.
std::string short_name(std::string name) {
  for (const std::string_view noise : {"\xC2\xAE", " Encoder MFT", " MFT"}) {
    for (std::size_t at = name.find(noise); at != std::string::npos; at = name.find(noise)) {
      name.erase(at, noise.size());
    }
  }
  return name;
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

void draw_making(Canvas& canvas, const VideoStatus& status) {
  constexpr std::uint32_t kBehindFloorMs = 1000;
  constexpr std::uint32_t kWaitFloorMs = 100;
  canvas.heading("Frames per second, last 2 minutes");
  canvas.timeline(status.frames, status.frames_per_second);
  canvas.text(std::format("made {}   read {}   different {}   repeated {}   repeated overall {}",
                          latest(status.frames), latest(status.pictures), latest(status.distinct),
                          latest(status.repeats), share(status.repeats_total, status.frames_total)),
              true);
  canvas.text(std::format("visualizer clock: asked {}   held back {}   jumps {}   largest step {:.1f} ms",
                          status.clock.reads, status.clock.held_back, status.clock.jumps,
                          milliseconds(status.clock.largest_step_us)),
              true);
  const GraphicsFigures& graphics = status.graphics;
  canvas.text(std::format("presents {}  taken {}  on GPU {}  missed {}  unreadable {}  take max {:.1f} ms",
                          graphics.presents, graphics.captured, graphics.shared, graphics.unmatched,
                          graphics.unreadable, milliseconds(graphics.longest_capture_us)),
              true);
  canvas.text(std::format("failed {} (last {:#x})", graphics.present_failures, graphics.last_failure), true);
  canvas.text(std::format("asked: min {}  vis {}  cloak {}  top {}  faked {}  occl {}",
                          graphics.iconic_questions, graphics.visible_questions, graphics.cloak_questions,
                          graphics.top_questions, graphics.answers_changed, graphics.occlusion_hidden),
              true);
  // What moves on the device, and the frames held instead of encoded - by why.
  canvas.heading("New pictures a second (what moves on the TV)");
  canvas.timeline(status.new_pictures, status.frames_per_second);
  const std::uint32_t moving = latest(status.new_pictures);
  canvas.text(std::format("now {} of {}{}   longest still {} ms", moving, status.frames_per_second,
                          moving == 0 ? std::string() : std::format(" (1 in {})", (status.frames_per_second + moving - 1) / moving),
                          latest(status.still_ms)),
              true);
  if (status.stride > 1) {
    canvas.text(std::format("paced: 1 frame in {} gets a new picture - the encoder is not keeping up", status.stride));
  }
  constexpr double kMillisPerSecond = 1000.0;
  canvas.text(std::format("ahead of what the TV needs next: {}   encoder pace: {}",
                          status.ahead_ms == trace::kNotPlaying
                              ? std::string("not playing yet")
                              : std::format("{:.1f} s", status.ahead_ms / kMillisPerSecond),
                          status.encoder_pace == 0 ? std::string("not measured yet")
                                                   : std::format("~{} pictures a second", status.encoder_pace)),
              true);
  canvas.text(std::format("held: nothing new {}   paced {}   encoder busy {}   too late {}   too heavy {}   passed {}",
                          status.held.unchanged, status.held.paced, status.held.busy, status.held.late,
                          status.held.heavy, status.held.passed),
              true);
  if (!status.suggestion.empty()) {
    canvas.text(status.suggestion);
  }
  canvas.heading("Behind the sound (ms)");
  canvas.timeline(status.behind_ms, kBehindFloorMs);
  canvas.text(std::format("now {}   catch-up frames {}", latest(status.behind_ms), status.catch_up_total),
              true);
  canvas.heading("Sound waiting for the picture (ms per second)");
  canvas.timeline(status.waited_ms, kWaitFloorMs);
  const video::SendFigures& sent = status.sent;
  canvas.text(
      std::format("waits {}   total {} ms   longest {} ms", sent.waits, sent.waited_ms, sent.longest_wait_ms),
      true);
}

void draw_sending(Canvas& canvas, const VideoStatus& status) {
  constexpr std::uint64_t kKilo = 1024;
  const video::SendFigures& sent = status.sent;
  canvas.heading("Sent, this stream");
  canvas.text(std::format("fragments {}   without picture {}   frames {}   left out {}", sent.fragments,
                          sent.fragments_without_video, sent.frames_written, sent.frames_left_out));
  canvas.text(std::format("queued {}   dropped {}   video {} KB   audio {} KB", status.queued, status.dropped,
                          sent.video_bytes / kKilo, sent.audio_bytes / kKilo),
              true);
  // What it took to keep the picture under its ceiling (quality mode; rate_guard.h): only
  // when it took anything - a picture that fits shows nothing here.
  const video::WeightFigures& weight = status.weight;
  if (weight.episodes != 0) {
    canvas.text(std::format("too heavy {} times: QP {} now, keyframes {} (coarsest {}), {} frames raised   held for "
                            "weight {} pictures in {} calls for help{}",
                            weight.episodes, weight.quantiser, weight.key_quantiser, weight.highest,
                            weight.frames_raised, weight.held, weight.help_episodes,
                            weight.helping ? " - holding now" : ""),
                !weight.helping);
  }
}

// Microseconds as milliseconds: two decimals below one, one above.
std::string ms_text(std::uint32_t micros) {
  constexpr double kMicrosPerMilli = 1000.0;
  constexpr std::uint32_t kOneMilli = 1000;
  return micros < kOneMilli ? std::format("{:.2f}", static_cast<double>(micros) / kMicrosPerMilli)
                            : std::format("{:.1f}", static_cast<double>(micros) / kMicrosPerMilli);
}

// The axis of a stage's histogram, in ms.
std::string stage_axis_label(std::uint32_t lower_edge_us) {
  return lower_edge_us == 0 ? std::string() : ms_text(lower_edge_us);
}

// Microseconds that may run to seconds: whole ms below a second, seconds above.
std::string age_text(std::uint32_t micros) {
  constexpr std::uint32_t kSecond = 1000000;
  constexpr std::uint32_t kTenMillis = 10000;
  constexpr double kMicrosPerSecond = 1e6;
  constexpr double kMicrosPerMilli = 1000.0;
  if (micros >= kSecond) {
    return std::format("{:.1f} s", static_cast<double>(micros) / kMicrosPerSecond);
  }
  return micros >= kTenMillis ? std::format("{:.0f}", static_cast<double>(micros) / kMicrosPerMilli)
                              : ms_text(micros);
}
std::string age_axis_label(std::uint32_t lower_edge_us) {
  return lower_edge_us == 0 ? std::string() : age_text(lower_edge_us);
}

// A sync offset (biased, see SyncScale), signed ms: "+" the picture is ahead.
std::string sync_text(std::uint32_t biased) {
  constexpr double kMicrosPerMilli = 1000.0;
  const std::int64_t offset = video::SyncScale::unbiased(biased);
  return offset == 0 ? std::string("0")
                     : std::format("{:+.1f}", static_cast<double>(offset) / kMicrosPerMilli);
}
// The sync axis: whole ms ("-17", "+33"), a second as "1 s".
std::string sync_axis_label(std::uint32_t lower_edge) {
  constexpr double kMicrosPerMilli = 1000.0;
  constexpr std::int64_t kSecond = 1000000;
  if (lower_edge == 0) {
    return {};
  }
  const std::int64_t offset = video::SyncScale::unbiased(lower_edge);
  if (offset == 0) {
    return "0";
  }
  if (offset == kSecond || offset == -kSecond) {
    return offset > 0 ? "+1 s" : "-1 s";
  }
  return std::format("{:+.0f}", static_cast<double>(offset) / kMicrosPerMilli);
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
void draw_marked(Canvas& canvas, std::string_view title, const Timing& timing,
                 std::string (*axis)(std::uint32_t), std::string (*marks)(std::uint32_t)) {
  constexpr std::array<double, 5> kFractions{0.0, 0.5, 0.9, 0.99, 1.0};
  constexpr std::array<std::string_view, 5> kNames{"min", "med", "p90", "p99", "max"};
  canvas.heading(std::format("{} (ms)", title));
  if (timing.kept() == 0) {
    canvas.text("-", true);
    return;
  }
  // (Storage for the marks' words: the markers hold views of them.)
  std::array<std::string, kFractions.size() + 2> labels;
  std::vector<Canvas::Marker> markers;
  markers.reserve(labels.size());
  std::string summary;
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
  const bool lower =
      in_window != 0 && timing.smallest() < least && labels.at(kFractions.size()) != marks(least);
  const bool higher = timing.largest() > most && labels.at(kFractions.size() + 1) != marks(most);
  if (lower) {
    markers.push_back({.name = "low", .value_ms = timing.smallest(), .label = labels.at(kFractions.size())});
  }
  for (std::size_t index = 0; index < kFractions.size(); ++index) {
    const std::uint32_t value = timing.percentile(kFractions.at(index));
    labels.at(index) = marks(value);
    markers.push_back({.name = kNames.at(index), .value_ms = value, .label = labels.at(index)});
    summary += std::format("{}{} {}", summary.empty() ? "" : "   ", kNames.at(index), labels.at(index));
  }
  if (higher) {
    markers.push_back({.name = "peak", .value_ms = timing.largest(), .label = labels.at(kFractions.size() + 1)});
  }
  const auto recent = timing.recent_counts();
  canvas.histogram(window, Timing::ScaleType::kEdges, axis, markers, kSmallChart, recent);
  canvas.text(std::format("{}   (last {})", summary, timing.kept()), true);
  if (lower || higher) {
    canvas.text(std::format("of all {}:{}{}", in_window,
                            lower ? std::format("   low {}", labels.at(kFractions.size())) : "",
                            higher ? std::format("   peak {}", labels.at(kFractions.size() + 1)) : ""),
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
    canvas.text(std::format("medians: wrapping {}   waiting to be asked {}   giving {}   taking frames {}",
                            ms_text(status.encode_wrap.percentile(kMedian)),
                            ms_text(status.encode_wait.percentile(kMedian)),
                            ms_text(status.encode_give.percentile(kMedian)),
                            ms_text(status.encode_take.percentile(kMedian))),
                true);
  }
}

// A quantiser's axis: every fourth one named (the buckets are by twos).
std::string quantiser_axis_label(std::uint32_t lower_edge) {
  constexpr std::uint32_t kEvery = 4;
  return lower_edge % kEvery == 0 ? std::to_string(lower_edge) : std::string();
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
  std::vector<Canvas::LegendEntry> named;
  for (std::size_t index = 0; index < looks.size(); ++index) {
    const Look& look = looks.at(index);
    sizes.at(index) = stats.frame_bytes_counts(look.kind);
    quantisers.at(index) = stats.quantiser_counts(look.kind);
    size_series.at(index) = {.counts = sizes.at(index), .colour = look.colour};
    quantiser_series.at(index) = {.counts = quantisers.at(index), .colour = look.colour};
    if (stats.kind(look.kind).frames != 0) {
      named.push_back({.name = look.name, .colour = look.colour});
    }
  }
  canvas.heading("Frame size (bytes), by frame type, last 10 to 15 minutes");
  canvas.legend(named);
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
  canvas.text(std::format("video {}   audio {}   peak {}", stats.kbps_seconds_ago(0),
                          stats.audio_kbps_seconds_ago(0), stats.peak_kbps()),
              true);

  canvas.heading("Frame types");
  std::string kinds;
  for (const FrameKind kind : {FrameKind::Key, FrameKind::Intra, FrameKind::Predicted,
                               FrameKind::Bidirectional, FrameKind::Unknown}) {
    const VideoStats::PerKind figures = stats.kind(kind);
    if (figures.frames != 0) {
      kinds +=
          std::format("{}{} {} ({})   avg {:.1f} KB{}", kinds.empty() ? "" : "      ", kind_label(kind),
                      figures.frames, share(figures.frames, stats.frames()), figures.mean_bytes() / kKilo,
                      figures.quantiser_frames == 0 ? std::string()
                                                    : std::format("   qp {:.0f}", figures.mean_quantiser()));
    }
  }
  canvas.text(kinds.empty() ? std::string("-") : kinds);
  canvas.text(
      std::format("{:.3f} bit/pixel   IDR {} of bytes   {} frames since IDR", stats.bits_per_pixel(),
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
  std::string recent;
  for (std::size_t ago = 0; ago < VideoStats::kKeyframeLog; ++ago) {
    const VideoStats::KeyframeEntry entry = stats.keyframe_ago(ago);
    if (entry.reason == KeyframeReason::None) {
      break;
    }
    recent += std::format("{}{} {}", recent.empty() ? "" : "   ", entry.frame, reason_name(entry.reason));
  }
  canvas.text("recent keys: " + (recent.empty() ? std::string("-") : recent), true);
}

int draw(HDC dc, const RECT& client) {
  constexpr std::size_t kEventsShown = 4;
  const Theme theme = current_theme();
  fill(dc, client, theme.background);
  HGDIOBJ old_font = SelectObject(dc, theme.font);
  const VideoStatus status = VideoBoard::instance().snapshot();
  Canvas canvas(dc, client, theme);
  canvas.text(
      std::format("Picture: {}{}", status.state, status.problem.empty() ? "" : " - " + status.problem));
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
      std::format("{}  >  {} ({})    {}x{}  {} fps  {} kbit/s", status.visualiser, short_name(status.encoder),
                  kind, status.width, status.height, status.frames_per_second, status.kbps),
      true);
  const start_timeline::Snapshot start = start_timeline::snapshot();
  if (start.started) {
    const auto at = [&start](start_timeline::Stage stage) {
      const std::int32_t ms = start.ms.at(static_cast<std::size_t>(stage));
      return ms < 0 ? std::string("-") : std::to_string(ms);
    };
    canvas.heading("Start (ms after LOAD)");
    canvas.text(std::format("request {}  header {}  sound {}  picture {}  drawn {}  playing {}",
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

class VideoPage : public preferences_page_v3 {
 public:
  const char* get_name() override { return "Video"; }
  GUID get_guid() override { return pages::kVideoPage; }
  GUID get_parent_guid() override { return pages::kChromecastPage; }
  preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent,
                                             preferences_page_callback::ptr /*callback*/) override {
    // Painted again only when the board it shows has something new (and asking it so is
    // what tells a pipeline that a page is open: video_board.h).
    return fb2k::service_new<LivePageInstance>(parent, draw,
                                               [] { return VideoBoard::instance().version(); });
  }
};

preferences_page_factory_t<VideoPage> g_video_page;

}  // namespace
}  // namespace foc
