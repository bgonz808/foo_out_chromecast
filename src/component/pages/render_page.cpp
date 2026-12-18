// Preferences > Output > Chromecast > Render: how the cast picture is being made right
// now - the way the visualizer's picture comes (which hook, which route, how many
// copies), what each step of a frame takes and what they come to against the frame's
// time, what the hooks saw and kept, what was decided on the way, and what the figures
// suggest. The Video page has the histories; this is the shape - and where to look
// first when a visualizer's picture is missing, slow or on the wrong route.
#include <SDK/foobar2000.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

#include "../video/video_board.h"
#include "charts.h"
#include "core/diagnostics/resource_ledger.h"
#include "core/sync.h"
#include "core/timing/life_stages.h"
#include "live_page.h"
#include "page_ids.h"

namespace foc {
namespace {

constexpr double kMedian = 0.5;
constexpr double kNinetyNine = 0.99;
constexpr std::uint32_t kMicrosPerSecond = 1'000'000;
constexpr double kMicrosPerMilli = 1000.0;
constexpr std::uint64_t kBytesPerMegabyte = std::uint64_t{1} << 20U;

Line ms(std::uint32_t micros) {
  return micros < kMicrosPerMilli ? Line("{} us", micros) : Line("{:.2f} ms", micros / kMicrosPerMilli);
}

// What a route is, in words: where the picture comes from, how it goes on, and the whole
// copies of it on the way (docs/picture-paths.md, "Copies, per route").
struct RouteWords {
  std::string_view source;
  std::string_view way;
  std::string_view copies;
};
RouteWords words_of(PictureRoute route) {
  switch (route) {
    case PictureRoute::Direct3dShared:
      return {"Direct3D swap chain (Present)", "shared texture", "1 copy on the card"};
    case PictureRoute::Direct3dReadback:
      return {"Direct3D swap chain (Present)", "read back to memory",
              "1 on the card, 1-2 in memory, 1 upload"};
    case PictureRoute::Direct2dProxy:
      return {"Direct2D on our texture (EndDraw)", "shared texture", "1 copy on the card"};
    case PictureRoute::Direct2dReadback:
      return {"Direct2D window target (EndDraw)", "read back to memory",
              "1 on the card, 1-2 in memory, 1 upload"};
    case PictureRoute::GdiCard:
      return {"GDI canvas (EndPaint)", "painted parts uploaded, shared texture", "1 copy on the card"};
    case PictureRoute::GdiMemory:
      return {"GDI canvas (EndPaint)", "memory", "1 in memory, 1 upload"};
    case PictureRoute::OpenGlDirect:
      return {"OpenGL (SwapBuffers)", "drawn into the shared texture", "1 copy on the card"};
    case PictureRoute::OpenGlShared:
      return {"OpenGL (SwapBuffers)", "given to Direct3D, shared texture", "2 copies on the card"};
    case PictureRoute::OpenGlReadback:
      return {"OpenGL (SwapBuffers)", "given to Direct3D, read back to memory",
              "2 on the card, 1-2 in memory"};
    case PictureRoute::OpenGlPixelBuffers:
      return {"OpenGL (SwapBuffers)", "pixel buffers to memory", "1 on the card, 1 in memory, 1 upload"};
    case PictureRoute::WindowRead:
      return {"its window, read (PrintWindow)", "memory", "Windows' own, then 1 in memory, 1 upload"};
    case PictureRoute::None:
      break;
  }
  return {"no picture taken yet", "-", "-"};
}

// One step of a frame: what it is, on whose thread, and its timing.
struct Step {
  std::string_view name;
  std::string_view thread;
  const video::StageDigest* timing = nullptr;
};

void draw_route(Canvas& canvas, const VideoStatus& status) {
  const RouteWords route = words_of(status.graphics.route);
  canvas.heading("Route");
  canvas.flow(
      {status.visualiser.empty() ? std::string_view("visualizer") : std::string_view(status.visualiser),
       route.source, route.way,
       status.gpu ? std::string_view("layout and conversion on the card")
                  : std::string_view("converted in memory"),
       status.encoder.empty() ? std::string_view("encoder") : std::string_view(status.encoder)});
  canvas.text(say("copies of the whole picture: {}", route.copies), true);
  canvas.text(
      say("frames: {}", status.on_demand ? "on demand (asked for one by one, each drawn for its own time)"
                                         : "live (taken as the visualizer draws them)"),
      true);
  const GraphicsFigures& graphics = status.graphics;
  if (graphics.share_refused != 0) {
    canvas.text(say("not shared on the card: reason {} (result {:#x})", graphics.share_refused,
                    graphics.share_result),
                true);
  }
}

void draw_budget(Canvas& canvas, const VideoStatus& status) {
  const std::uint32_t frame = kMicrosPerSecond / std::max<std::uint32_t>(status.frames_per_second, 1);
  const auto median = [](const video::StageDigest& timing) {
    return timing.kept() == 0 ? 0U : timing.percentile(kMedian);
  };
  // What the visualizer itself takes: on demand, from the ask to its picture, less our
  // taking of it.
  const std::uint32_t take = median(status.take);
  const std::uint32_t ask = median(status.ask);
  const std::uint32_t drawing = ask > take ? ask - take : 0;
  const std::uint32_t layout =
      median(status.compose_take) + median(status.compose_draw) + median(status.compose_end);
  const std::uint32_t convert = median(status.convert);
  const std::uint32_t encoder = median(status.encode_wait) + median(status.encode_give);
  canvas.heading(say("A frame's time: {} at {} a second (medians)", ms(frame), status.frames_per_second));
  // (The words outlive the parts that point at them.)
  const std::array<Line, 5> words{status.on_demand ? ms(drawing) : Line("(live: its own pace)"), ms(take),
                                  ms(layout), ms(convert), ms(encoder)};
  const std::array<Canvas::Part, 5> parts{
      Canvas::Part{.name = "visualizer draws", .value = drawing, .words = words.at(0)},
      Canvas::Part{.name = "taking its picture", .value = take, .words = words.at(1)},
      Canvas::Part{.name = "layout", .value = layout, .words = words.at(2)},
      Canvas::Part{.name = "conversion", .value = convert, .words = words.at(3)},
      Canvas::Part{.name = "encoder (its own thread)", .value = encoder, .words = words.at(4)}};
  canvas.parts(parts, frame);
  const std::uint32_t sum = drawing + take + layout + convert + encoder;
  constexpr std::uint32_t kPercent = 100;
  canvas.text(say("in all {} of {}: {}% of the frame", ms(sum), ms(frame),
                  (static_cast<std::uint64_t>(sum) * kPercent) / frame));
}

// What the band does to cost the card less: its shadows' scale (and why it changed), and its text laid
// from the copy kept of it. Nothing before a band is timed.
void draw_band_levers(Canvas& canvas, const VideoStatus& status) {
  if (status.card_shadows.kept() == 0) {
    return;
  }
  if (status.shadow_fixed) {
    canvas.text(say("Band shadows: 1 pixel to {} each way (set)", status.shadow_scale), true);
  } else if (status.shadow_why.empty()) {
    canvas.text(
        say("Band shadows: 1 pixel to {} each way (as fine as their softness shows)", status.shadow_scale),
        true);
  } else {
    const auto since = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() -
                                                                        status.shadow_changed);
    canvas.text(say("Band shadows: 1 pixel to {} each way: {}, {} s ago", status.shadow_scale,
                    status.shadow_why, since.count()),
                true);
  }
  if (!status.band_every_picture.empty()) {
    canvas.text(say("Band drawn anew in every picture: {}", status.band_every_picture), true);
  }
  if (status.text_reused > 0) {
    canvas.text(say("Band text reused in {} pictures", status.text_reused), true);
  }
}

void draw_steps(Canvas& canvas, const VideoStatus& status) {
  canvas.heading("Steps (last ~2000 pictures)");
  canvas.row("", {"median", "99th", "thread"}, true);
  const std::array<Step, 14> steps{
      Step{.name = "Ask to picture (on demand)", .thread = "picture", .timing = &status.ask},
      Step{.name = "Taking the picture", .thread = "visualizer", .timing = &status.take},
      Step{.name = "Layout: picture in", .thread = "picture", .timing = &status.compose_take},
      Step{.name = "Layout: drawing", .thread = "picture", .timing = &status.compose_draw},
      Step{.name = "Layout: finishing", .thread = "picture", .timing = &status.compose_end},
      Step{.name = "Band: backdrop", .thread = "card", .timing = &status.card_backdrop},
      Step{.name = "Band: shadows", .thread = "card", .timing = &status.card_shadows},
      Step{.name = "Band: cases", .thread = "card", .timing = &status.card_cases},
      Step{.name = "Band: cover fill", .thread = "card", .timing = &status.card_fill},
      Step{.name = "Band: text", .thread = "card", .timing = &status.card_text},
      Step{.name = "Conversion to NV12", .thread = "picture", .timing = &status.convert},
      Step{.name = "Handing to the encoder's thread", .thread = "picture", .timing = &status.encode},
      Step{.name = "Encoder: waiting to be asked", .thread = "encoder", .timing = &status.encode_wait},
      Step{.name = "Encoder: giving the picture", .thread = "encoder", .timing = &status.encode_give}};
  for (const Step& step : steps) {
    if (step.timing->kept() == 0) {
      continue;
    }
    canvas.row(step.name,
               {ms(step.timing->percentile(kMedian)), ms(step.timing->percentile(kNinetyNine)), step.thread});
  }
  draw_band_levers(canvas, status);
}

// What setting each part up and letting it go took (the last time, and the longest
// since foobar2000 started), and how long the gaps between streams have been: what a
// part costs to get back against how often it would have to be.
void draw_stages(Canvas& canvas) {
  const life_stages::Snapshot now = life_stages::snapshot();
  canvas.heading("Setting up and letting go (last; longest; times)");
  canvas.row("", {"set up", "let go"}, true);
  for (std::size_t part = 0; part < life_stages::kParts; ++part) {
    const life_stages::Figures& up = now.parts.at(part).at(0);
    const life_stages::Figures& down = now.parts.at(part).at(1);
    if (up.count == 0 && down.count == 0) {
      continue;
    }
    const auto cell = [](const life_stages::Figures& figures) {
      return figures.count == 0
                 ? Line("-")
                 : Line("{}; {}; {}", ms(figures.last_us), ms(figures.longest_us), figures.count);
    };
    canvas.row(life_stages::name(static_cast<life_stages::Part>(part)), {cell(up), cell(down)});
  }
  Line gaps;
  constexpr std::uint32_t kMsPerSecond = 1000;
  for (std::size_t bucket = 0; bucket < now.gaps.size(); ++bucket) {
    if (now.gaps.at(bucket) == 0) {
      continue;
    }
    const bool last = bucket == life_stages::kGapLimitsMs.size();
    const std::uint32_t limit = life_stages::kGapLimitsMs.at(last ? bucket - 1 : bucket);
    const Line length = limit < kMsPerSecond ? Line("{} ms", limit) : Line("{} s", limit / kMsPerSecond);
    gaps.append("{}{} {}: {}", gaps.empty() ? "" : "   ", last ? "over" : "to", length, now.gaps.at(bucket));
  }
  canvas.text(say("Gaps between streams - {}", gaps.empty() ? std::string_view("none yet") : gaps.view()),
              true);
  // Whether our threads (and a visualizer's, in our hooks) keep each other from working.
  canvas.text(say("Waits for each other's locks, since foobar2000 started - {}", lock_waits_text()), true);
  canvas.text(say("Held now (after a cast: to be nothing but what rests) - {}", resources::text()), true);
}

void draw_hooks(Canvas& canvas, const VideoStatus& status) {
  const GraphicsFigures& graphics = status.graphics;
  canvas.heading("Hooks, since foobar2000 started");
  canvas.text(say("drawing surfaces watched {}   let go of {}   kept now {}", graphics.swap_chains,
                  graphics.let_go, graphics.swap_chains - std::min(graphics.let_go, graphics.swap_chains)),
              true);
  canvas.text(say("finished pictures seen {}   taken {}   of those on the card {}   unreadable {}",
                  graphics.presents, graphics.captured, graphics.shared, graphics.unreadable),
              true);
  canvas.text(say("Direct2D on our texture {}   OpenGL contexts {}   draws held back {}   failed presents {}",
                  graphics.drawn_on_card, graphics.gl_contexts, graphics.paced, graphics.present_failures),
              true);
  canvas.text(say("GDI paints widened past the screen {}   scrolls in our canvas {}", graphics.paints_widened,
                  graphics.scrolls_ours),
              true);
  canvas.text(
      say("GDI canvas to the card: pictures {}   whole {}   scrolls rolled {}   moved on the card {}   "
          "uploaded {} MB",
          graphics.canvas_pictures, graphics.canvas_whole, graphics.canvas_rolls, graphics.canvas_moves,
          graphics.canvas_bytes / kBytesPerMegabyte),
      true);
  canvas.text(
      say("clock asked {}   \"is it visible\" answered {}   notifications kept from it {}",
          status.clock.reads,
          graphics.visible_questions + graphics.iconic_questions + graphics.cloak_questions, graphics.muted),
      true);
  canvas.text(say("pictures of no hosted window {}   device losses {}   \"occluded\" presents passed on "
                  "{}   longest taking {}",
                  graphics.unmatched, graphics.device_losses, graphics.occlusion_hidden,
                  ms(graphics.longest_capture_us)),
              true);
}

// What was decided on the way to this route, and what went wrong: the latest last.
void draw_decisions(Canvas& canvas, const VideoStatus& status) {
  constexpr std::size_t kShown = 6;
  canvas.heading("Decisions");
  if (status.events.empty()) {
    canvas.text("none", true);
    return;
  }
  const std::size_t first = status.events.size() > kShown ? status.events.size() - kShown : 0;
  for (std::size_t index = first; index < status.events.size(); ++index) {
    canvas.text(status.events[index], true);
  }
}

// What the figures suggest; never done by itself.
void draw_suggestions(Canvas& canvas, const VideoStatus& status) {
  constexpr std::uint32_t kPercent = 100;
  constexpr std::uint32_t kBusy = 50;       // percent of a frame
  constexpr std::uint64_t kFewRepeats = 5;  // percent of the frames
  const std::uint32_t frame = kMicrosPerSecond / std::max<std::uint32_t>(status.frames_per_second, 1);
  canvas.heading("Suggestions");
  bool any = false;
  if (status.encode_wait.kept() != 0) {
    const std::uint32_t encoder =
        status.encode_wait.percentile(kMedian) + status.encode_give.percentile(kMedian);
    if ((static_cast<std::uint64_t>(encoder) * kPercent) / frame >= kBusy) {
      canvas.text(
          say("The encoder takes {} of each {} frame: less effort (Codec page, or per visualizer), a smaller "
              "picture or fewer frames a second would give it room.",
              ms(encoder), ms(frame)));
      any = true;
    }
  }
  if (status.frames_total != 0 && (status.repeats_total * kPercent) / status.frames_total >= kFewRepeats &&
      !status.on_demand) {
    canvas.text("Frames are repeated: with frames on demand (Advanced) each frame gets its own picture.");
    any = true;
  }
  const PictureRoute route = status.graphics.route;
  if (route == PictureRoute::WindowRead || route == PictureRoute::Direct3dReadback ||
      route == PictureRoute::Direct2dReadback || route == PictureRoute::GdiMemory) {
    canvas.text("Pictures go through memory: a hardware encoder with zero copy on keeps them on the card.");
    any = true;
  }
  if (!any) {
    canvas.text("none", true);
  }
}

int draw(HDC dc, const RECT& client, const VideoStatus& status) {
  const Theme theme = current_theme();
  fill(dc, client, theme.background);
  HGDIOBJ old_font = SelectObject(dc, theme.font);
  Canvas canvas(dc, client, theme);
  canvas.text(say("Picture: {}{}{}   {}x{}  {} a second", status.state, status.problem.empty() ? "" : " - ",
                  status.problem, status.width, status.height, status.frames_per_second));
  if (status.encoder.empty()) {
    canvas.text("Nothing is being made: cast with a visualizer (Chromecast preview > right-click).", true);
    SelectObject(dc, old_font);
    return canvas.height(client);
  }
  draw_route(canvas, status);
  draw_budget(canvas, status);
  draw_steps(canvas, status);
  draw_stages(canvas);
  draw_hooks(canvas, status);
  draw_decisions(canvas, status);
  draw_suggestions(canvas, status);
  SelectObject(dc, old_font);
  return canvas.height(client);
}

// The page, with the board's figures kept from one painting to the next (their room reused).
class RenderContent final : public PageContent {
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

class RenderPage : public preferences_page_v3 {
 public:
  const char* get_name() override { return "Render"; }
  GUID get_guid() override { return pages::kRenderPage; }
  GUID get_parent_guid() override { return pages::kChromecastPage; }
  preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent,
                                             preferences_page_callback::ptr callback) override {
    return fb2k::service_new<LivePageInstance>(parent, std::make_shared<RenderContent>(), std::move(callback),
                                               get_name());
  }
};

preferences_page_factory_t<RenderPage> g_render_page;

}  // namespace
}  // namespace foc
