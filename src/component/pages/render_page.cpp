// Preferences > Output > Chromecast > Render: how the cast picture is being made right
// now - the way the visualizer's picture comes (which hook, which route, how many
// copies), what each step of a frame takes and what they come to against the frame's
// time, what the hooks saw and kept, what was decided on the way, and what the figures
// suggest. The Video page has the histories; this is the shape - and where to look
// first when a visualizer's picture is missing, slow or on the wrong route.
#include <SDK/foobar2000.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include "../video/video_board.h"
#include "core/diagnostics/resource_ledger.h"
#include "core/sync.h"
#include "core/timing/life_stages.h"
#include "charts.h"
#include "live_page.h"
#include "page_ids.h"

namespace foc {
namespace {

constexpr double kMedian = 0.5;
constexpr double kNinetyNine = 0.99;
constexpr std::uint32_t kMicrosPerSecond = 1'000'000;
constexpr double kMicrosPerMilli = 1000.0;
constexpr std::uint64_t kBytesPerMegabyte = std::uint64_t{1} << 20U;

std::string ms(std::uint32_t micros) {
  return micros < kMicrosPerMilli ? std::format("{} us", micros)
                                  : std::format("{:.2f} ms", micros / kMicrosPerMilli);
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
  const std::array<std::string, 5> boxes{
      status.visualiser.empty() ? std::string("visualizer") : status.visualiser, std::string(route.source),
      std::string(route.way),
      status.gpu ? std::string("layout and conversion on the card") : std::string("converted in memory"),
      status.encoder.empty() ? std::string("encoder") : status.encoder};
  canvas.flow(boxes);
  canvas.text(std::format("copies of the whole picture: {}", route.copies), true);
  canvas.text(std::format("frames: {}", status.on_demand
                                            ? "on demand (asked for one by one, each drawn for its own time)"
                                            : "live (taken as the visualizer draws them)"),
              true);
  const GraphicsFigures& graphics = status.graphics;
  if (graphics.share_refused != 0) {
    canvas.text(std::format("not shared on the card: reason {} (result {:#x})", graphics.share_refused,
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
  canvas.heading(
      std::format("A frame's time: {} at {} a second (medians)", ms(frame), status.frames_per_second));
  const std::array<Canvas::Part, 5> parts{
      Canvas::Part{.name = "visualizer draws",
                   .value = drawing,
                   .words = status.on_demand ? ms(drawing) : "(live: its own pace)"},
      Canvas::Part{.name = "taking its picture", .value = take, .words = ms(take)},
      Canvas::Part{.name = "layout", .value = layout, .words = ms(layout)},
      Canvas::Part{.name = "conversion", .value = convert, .words = ms(convert)},
      Canvas::Part{.name = "encoder (its own thread)", .value = encoder, .words = ms(encoder)}};
  canvas.parts(parts, frame);
  const std::uint32_t sum = drawing + take + layout + convert + encoder;
  constexpr std::uint32_t kPercent = 100;
  canvas.text(std::format("in all {} of {}: {}% of the frame", ms(sum), ms(frame),
                          (static_cast<std::uint64_t>(sum) * kPercent) / frame));
}

void draw_steps(Canvas& canvas, const VideoStatus& status) {
  canvas.heading("Steps (last ~2000 pictures)");
  const std::array<std::string, 3> titles{"median", "99th", "thread"};
  canvas.row("", titles, true);
  const std::array<Step, 9> steps{
      Step{.name = "Ask to picture (on demand)", .thread = "picture", .timing = &status.ask},
      Step{.name = "Taking the picture", .thread = "visualizer", .timing = &status.take},
      Step{.name = "Layout: picture in", .thread = "picture", .timing = &status.compose_take},
      Step{.name = "Layout: drawing", .thread = "picture", .timing = &status.compose_draw},
      Step{.name = "Layout: finishing", .thread = "picture", .timing = &status.compose_end},
      Step{.name = "Conversion to NV12", .thread = "picture", .timing = &status.convert},
      Step{.name = "Handing to the encoder's thread", .thread = "picture", .timing = &status.encode},
      Step{.name = "Encoder: waiting to be asked", .thread = "encoder", .timing = &status.encode_wait},
      Step{.name = "Encoder: giving the picture", .thread = "encoder", .timing = &status.encode_give}};
  for (const Step& step : steps) {
    if (step.timing->kept() == 0) {
      continue;
    }
    const std::array<std::string, 3> cells{ms(step.timing->percentile(kMedian)),
                                           ms(step.timing->percentile(kNinetyNine)),
                                           std::string(step.thread)};
    canvas.row(step.name, cells);
  }
}

// What setting each part up and letting it go took (the last time, and the longest
// since foobar2000 started), and how long the gaps between streams have been: what a
// part costs to get back against how often it would have to be.
void draw_stages(Canvas& canvas) {
  const life_stages::Snapshot now = life_stages::snapshot();
  canvas.heading("Setting up and letting go (last; longest; times)");
  const std::array<std::string, 2> titles{"set up", "let go"};
  canvas.row("", titles, true);
  for (std::size_t part = 0; part < life_stages::kParts; ++part) {
    const life_stages::Figures& up = now.parts.at(part).at(0);
    const life_stages::Figures& down = now.parts.at(part).at(1);
    if (up.count == 0 && down.count == 0) {
      continue;
    }
    const auto cell = [](const life_stages::Figures& figures) {
      return figures.count == 0
                 ? std::string("-")
                 : std::format("{}; {}; {}", ms(figures.last_us), ms(figures.longest_us), figures.count);
    };
    const std::array<std::string, 2> cells{cell(up), cell(down)};
    canvas.row(life_stages::name(static_cast<life_stages::Part>(part)), cells);
  }
  std::string gaps;
  constexpr std::uint32_t kMsPerSecond = 1000;
  for (std::size_t bucket = 0; bucket < now.gaps.size(); ++bucket) {
    if (now.gaps.at(bucket) == 0) {
      continue;
    }
    const bool last = bucket == life_stages::kGapLimitsMs.size();
    const std::uint32_t limit = life_stages::kGapLimitsMs.at(last ? bucket - 1 : bucket);
    const std::string length = limit < kMsPerSecond ? std::format("{} ms", limit)
                                                    : std::format("{} s", limit / kMsPerSecond);
    gaps += std::format("{}{} {}: {}", gaps.empty() ? "" : "   ", last ? "over" : "to", length,
                        now.gaps.at(bucket));
  }
  canvas.text("Gaps between streams - " + (gaps.empty() ? std::string("none yet") : gaps), true);
  // Whether our threads (and a visualizer's, in our hooks) keep each other from working.
  canvas.text("Waits for each other's locks, since foobar2000 started - " + lock_waits_text(), true);
  canvas.text("Held now (after a cast: to be nothing but what rests) - " + resources::text(), true);
}

void draw_hooks(Canvas& canvas, const VideoStatus& status) {
  const GraphicsFigures& graphics = status.graphics;
  canvas.heading("Hooks, since foobar2000 started");
  canvas.text(
      std::format("drawing surfaces watched {}   let go of {}   kept now {}", graphics.swap_chains,
                  graphics.let_go, graphics.swap_chains - std::min(graphics.let_go, graphics.swap_chains)),
      true);
  canvas.text(std::format("finished pictures seen {}   taken {}   of those on the card {}   unreadable {}",
                          graphics.presents, graphics.captured, graphics.shared, graphics.unreadable),
              true);
  canvas.text(
      std::format("Direct2D on our texture {}   OpenGL contexts {}   draws held back {}   failed presents {}",
                  graphics.drawn_on_card, graphics.gl_contexts, graphics.paced, graphics.present_failures),
      true);
  canvas.text(std::format("GDI paints widened past the screen {}   scrolls in our canvas {}",
                          graphics.paints_widened, graphics.scrolls_ours),
              true);
  canvas.text(
      std::format(
          "GDI canvas to the card: pictures {}   whole {}   scrolls rolled {}   moved on the card {}   "
          "uploaded {} MB",
          graphics.canvas_pictures, graphics.canvas_whole, graphics.canvas_rolls, graphics.canvas_moves,
          graphics.canvas_bytes / kBytesPerMegabyte),
      true);
  canvas.text(std::format("clock asked {}   \"is it visible\" answered {}   notifications kept from it {}",
                          status.clock.reads,
                          graphics.visible_questions + graphics.iconic_questions + graphics.cloak_questions,
                          graphics.muted),
              true);
  canvas.text(
      std::format("pictures of no hosted window {}   device losses {}   \"occluded\" presents passed on "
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
          std::format("The encoder takes {} of each {} frame: a faster speed (Codec page), a smaller "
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

int draw(HDC dc, const RECT& client) {
  const Theme theme = current_theme();
  fill(dc, client, theme.background);
  HGDIOBJ old_font = SelectObject(dc, theme.font);
  const VideoStatus status = VideoBoard::instance().snapshot();
  Canvas canvas(dc, client, theme);
  canvas.text(std::format("Picture: {}{}   {}x{}  {} a second", status.state,
                          status.problem.empty() ? "" : " - " + status.problem, status.width, status.height,
                          status.frames_per_second));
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

class RenderPage : public preferences_page_v3 {
 public:
  const char* get_name() override { return "Render"; }
  GUID get_guid() override { return pages::kRenderPage; }
  GUID get_parent_guid() override { return pages::kChromecastPage; }
  preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent,
                                             preferences_page_callback::ptr /*callback*/) override {
    // Painted again only when the board it shows has something new (and asking it so is
    // what tells a pipeline that a page is open: video_board.h).
    return fb2k::service_new<LivePageInstance>(parent, draw,
                                               [] { return VideoBoard::instance().version(); });
  }
};

preferences_page_factory_t<RenderPage> g_render_page;

}  // namespace
}  // namespace foc
