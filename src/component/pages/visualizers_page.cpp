// Playback > Output > Chromecast > Render > Visualizers: one row per installed visualizer (the
// user, 2026-12-06/07: "Row per Viz"; "this MUST be represented in that Visualizers panel"; the
// layout as reviewed in mockups that day):
//   icon | Visualizer | Render | Enc. effort | Res. | FPS | (target) | Draw | Enc | Frame
// - the icon: Windows' stock error (it has crashed foobar2000) or warning (it habitually falls
//   short of its target); a click on it, or a right click on the row, opens its menu;
// - the name: the cast's choice (filled when chosen); a click chooses it;
// - Render, Enc. effort, (target): dropdowns, dim when they follow the Codec page or the cast's
//   rate, "*" a visualizer's own default (Faster for MilkDrop's presets);
// - Res., FPS, Draw, Enc, Frame: the one being cast now, live (the last ~2000 frames, ~30 s of
//   pictures a second); the others as their last cast ended; "-" where never cast.
//   Draw: its own drawing; Enc: the encoder's time; Frame: the whole frame; at the mark chosen
//   under the table (median, p90, p95, p99, max), in ms.
// Edits wait for Apply (a crash's Clear too) and are taken where a stream begins; the mark is a
// view's choice, taken at once.
//
// Cheap (the user: "Ensure the drawing, allocs, stats, all cheap, no churn of allocs"): the
// visualizers, their records and summaries read when the page opens; the icons, the combo box
// theme and the small font made once; the columns measured once per font; a painting asks the
// heap for nothing (fixed text, the click places' room kept); painted again on a change only.
#include <SDK/foobar2000.h>

#include <SDK/configStore.h>
#include <Uxtheme.h>
#include <shellapi.h>
#include <vssym32.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../video/copy_graphics.h"
#include "../video/safety/visualizer_guard.h"
#include "../video/video_board.h"
#include "../video/video_settings.h"
#include "../video/visualizers/visualizer_choices.h"
#include "charts.h"
#include "component/settings.h"
#include "controls.h"
#include "core/attributes.h"
#include "core/video/host/visualizer_defaults.h"
#include "core/video/route/route_plan.h"
#include "core/video/stats/visualizer_summary.h"
#include "live_page.h"
#include "page_ids.h"

namespace foc {
namespace {

using video::VisualizerSize;
using video::VisualizerSpeed;
using video::VisualizerSummary;

// Render's choices as offered (Auto first), and each one's size.
constexpr std::array<std::string_view, video::kVisualizerSizes> kRenderNames{"Auto", "Full", "1440p", "1080p",
                                                                             "720p"};
constexpr std::array<VisualizerSize, video::kVisualizerSizes> kRenderSizes{
    VisualizerSize::Auto, VisualizerSize::Whole, VisualizerSize::Within1440p, VisualizerSize::Within1080p,
    VisualizerSize::Within720p};
constexpr std::array<std::string_view, 3> kCodecSpeedNames{"Faster", "Balanced", "Better"};
constexpr std::array<std::uint32_t, 3> kLowerTargets{30, 20, 15};  // (Auto and the cast's rate come first)
// The marks to choose from, and where each is in a summary's marks (min, median, p90, p95, p99, max).
constexpr std::array<std::string_view, 5> kMarkNames{"median", "p90", "p95", "p99", "max"};
constexpr std::array<std::size_t, 5> kMarkAt{1, 2, 3, 4, 5};
constexpr std::size_t kDefaultMark = 3;  // p99
constexpr const char* kMarkKey = "foo_out_chromecast.page.visualizers_mark";
constexpr std::size_t kPastCrashesShown = 3;
constexpr std::array<std::string_view, 2> kPrefer{"FPS", "Resolution"};
constexpr std::size_t kLiveSeconds = 30;  // the FPS of the one being cast: its last half minute
constexpr std::string_view kOwnComponent = "foo_out_chromecast";

std::string_view speed_name(VisualizerSpeed speed) {
  switch (speed) {
    case VisualizerSpeed::Faster:
      return "Faster";
    case VisualizerSpeed::Balanced:
      return "Balanced";
    case VisualizerSpeed::Better:
      return "Better";
    case VisualizerSpeed::AsCodec:
      break;
  }
  return "Codec";
}

// How its pictures come, in a word (the row's menu).
std::string_view route_word(std::uint32_t route) {
  switch (static_cast<PictureRoute>(route)) {
    case PictureRoute::Direct3dShared:
    case PictureRoute::Direct3dReadback:
      return "Direct3D";
    case PictureRoute::Direct2dProxy:
    case PictureRoute::Direct2dReadback:
      return "Direct2D";
    case PictureRoute::GdiCard:
    case PictureRoute::GdiMemory:
      return "GDI";
    case PictureRoute::OpenGlDirect:
    case PictureRoute::OpenGlShared:
    case PictureRoute::OpenGlReadback:
    case PictureRoute::OpenGlPixelBuffers:
      return "OpenGL";
    case PictureRoute::WindowRead:
      return "its window, read";
    case PictureRoute::None:
      break;
  }
  return "";
}

// An element's name for the table: the graphics APIs' long names shortened (the user:
// "replace Direct2D with D2D in names and get a shorter LHS").
std::string short_name(std::string_view name) {
  constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kShorter{
      std::pair<std::string_view, std::string_view>{"Direct2D", "D2D"},
      std::pair<std::string_view, std::string_view>{"Direct3D", "D3D"}};
  std::string shorter(name);
  for (const auto& [long_name, short_one] : kShorter) {
    for (std::size_t at = shorter.find(long_name); at != std::string::npos;
         at = shorter.find(long_name, at)) {
      shorter.replace(at, long_name.size(), short_one);
      at += short_one.size();
    }
  }
  return shorter;
}

// A report's time (FILETIME ticks) as the local date and minute.
Line local_time(std::int64_t written) {
  constexpr unsigned kLowBits = 32;
  const auto ticks = static_cast<std::uint64_t>(written);
  const FILETIME utc{.dwLowDateTime = static_cast<DWORD>(ticks & 0xFFFFFFFFU),
                     .dwHighDateTime = static_cast<DWORD>(ticks >> kLowBits)};
  SYSTEMTIME universal{};
  SYSTEMTIME local{};
  if (FileTimeToSystemTime(&utc, &universal) == 0 ||
      SystemTimeToTzSpecificLocalTime(nullptr, &universal, &local) == 0) {
    return {std::string_view("-")};
  }
  return Line("{:04}-{:02}-{:02} {:02}:{:02}", local.wYear, local.wMonth, local.wDay, local.wHour,
              local.wMinute);
}

// A Windows stock icon, small (the caller's to destroy); none if Windows gives none.
HICON stock_icon(SHSTOCKICONID which) {
  SHSTOCKICONINFO info{};
  info.cbSize = sizeof(info);
  return SHGetStockIconInfo(which, SHGSI_ICON | SHGSI_SMALLICON, &info) >= 0 ? info.hIcon : nullptr;
}

class VisualizersContent final : public PageContent {
 public:
  VisualizersContent()
      : use_kept_(visualizers::in_use()),
        use_edited_(use_kept_),
        prefer_kept_(visualizers::prefer_fps()),
        prefer_edited_(prefer_kept_),
        error_icon_(stock_icon(SIID_ERROR)),
        warning_icon_(stock_icon(SIID_WARNING)),
        mark_(static_cast<std::size_t>(std::clamp<std::int64_t>(
            fb2k::configStore::get()->getConfigInt(kMarkKey, kDefaultMark), 0, kMarkNames.size() - 1))) {
    const settings::PictureFormat format = settings::picture_format();
    codec_speed_ = format.speed;
    cast_fps_ = format.frames_per_second;
    read_visualizers();
    read_crashes();
    constexpr std::size_t kHitsPerRow = 5;
    constexpr std::size_t kOtherHits = 3;  // the mark, Prefer, Show folder
    hits_.reserve((rows_.size() * kHitsPerRow) + kOtherHits);
    row_tops_.reserve(rows_.size());
  }

  ~VisualizersContent() override {
    let_go_faces();
    if (faces_dc_ != nullptr) {
      DeleteDC(faces_dc_);
    }
    if (combo_theme_ != nullptr) {
      CloseThemeData(combo_theme_);
    }
    for (HICON icon : {error_icon_, warning_icon_}) {
      if (icon != nullptr) {
        DestroyIcon(icon);
      }
    }
    for (HFONT font : {small_font_, table_font_}) {
      if (font != nullptr) {
        DeleteObject(font);
      }
    }
  }
  VisualizersContent(const VisualizersContent&) = delete;
  VisualizersContent& operator=(const VisualizersContent&) = delete;
  VisualizersContent(VisualizersContent&&) = delete;
  VisualizersContent& operator=(VisualizersContent&&) = delete;

  int draw(HDC dc, const RECT& area) override {
    const Clock::time_point began = Clock::now();
    // A part of the window only (the live row, or an uncovered strip): the rest - and the
    // click targets, the rows' places - stay as the last whole painting left them.
    RECT clip{};
    GetClipBox(dc, &clip);
    part_ = clip.top > std::max(area.top, 0L) || clip.bottom < area.bottom;
    open_combo_theme();
    const Theme theme = current_theme();
    fill(dc, area, theme.background);
    HGDIOBJ old_font = SelectObject(dc, theme.font);
    Canvas canvas(dc, area, theme);
    if (!part_) {
      VideoBoard::instance().snapshot(status_);
      hits_.clear();
      row_tops_.clear();
      painted_version_ = page_version();
      area_top_ = static_cast<int>(area.top);
      live_row_ = kNoRow;
    }
    live_painted_ = VideoBoard::instance().live_version();
    VideoBoard::instance().live(live_);
    prepare_fonts(canvas);
    table(canvas);
    past(canvas);
    SelectObject(dc, old_font);
    if (part_ && Clock::now() - began > kRowBudget) {
      slow_until_ = Clock::now() + kSlowFor;  // (painting the row took too long: once a second a while)
    }
    return canvas.height(area);
  }

  // The live row's tick: ~12 a second while a visualizer is cast and painting its row stays
  // within its budget; otherwise once a second.
  [[nodiscard]] unsigned refresh_ms() override {
    constexpr unsigned kLiveMs = 83;
    return live_row_ != kNoRow && Clock::now() >= slow_until_ ? kLiveMs : kTickMs;
  }

  // Between the board's changes: only the live row, when its figures moved.
  [[nodiscard]] std::optional<std::span<const Rows>> changed_rows() override {
    if (page_version() != painted_version_) {
      return std::nullopt;  // more than the live row: the version decides (all of it)
    }
    if (live_row_ == kNoRow || live_row_ >= row_tops_.size() ||
        VideoBoard::instance().live_version() == live_painted_) {
      return std::span<const Rows>{};
    }
    const int top = row_tops_.at(live_row_) - area_top_;
    live_rows_.front() = Rows{.top = top, .bottom = top + row_height_};
    return std::span<const Rows>(live_rows_);
  }

  // Painted again when the board shows something new (the row being cast) or the page's own
  // figures changed (an edit, the mark, a Clear).
  [[nodiscard]] std::optional<std::uint64_t> version() override { return page_version(); }
  [[nodiscard]] std::uint64_t page_version() const {
    constexpr unsigned kRevisionShift = 48;
    return VideoBoard::instance().version() ^ (revision_ << kRevisionShift);
  }

  bool click(POINT where) override {
    for (const Hit& hit : hits_) {
      if (PtInRect(&hit.place, where) != FALSE) {
        hit.act(*this, hit.index, hit.place);
        ++revision_;
        return true;
      }
    }
    return false;
  }

  // A double click on a visualizer's name: chosen, and applied at once.
  bool double_click(POINT where) override {
    for (const Hit& hit : hits_) {
      if (hit.act == &choose && PtInRect(&hit.place, where) != FALSE) {
        choose(*this, hit.index, hit.place);
        ++revision_;
        return true;
      }
    }
    return false;
  }

  // A right click on a row: its menu.
  bool context(POINT where) override {
    for (std::size_t index = 0; index < row_tops_.size(); ++index) {
      if (where.y >= row_tops_[index] && where.y < row_tops_[index] + row_height_) {
        row_menu(index, where);
        ++revision_;
        return true;
      }
    }
    return false;
  }

  bool over_control(POINT where) override {
    return std::ranges::any_of(hits_,
                               [&where](const Hit& hit) { return PtInRect(&hit.place, where) != FALSE; });
  }

  t_uint32 state() override {
    t_uint32 flags = static_cast<t_uint32>(preferences_state::dark_mode_supported) |
                     static_cast<t_uint32>(preferences_state::resettable);
    const bool edited = use_edited_ != use_kept_ || prefer_edited_ != prefer_kept_ ||
                        std::ranges::any_of(rows_, [](const Row& row) {
                          return !(row.edited == row.kept) || row.clear_crashes;
                        });
    if (edited) {
      flags |= static_cast<t_uint32>(preferences_state::changed);
    }
    return flags;
  }

  void apply() override {
    // A playing cast does the least that works (settings_scope.h): how it draws retuned, another
    // visualizer swapped in, its effort or Disabled a new stream.
    if (prefer_edited_ != prefer_kept_) {
      visualizers::set_prefer_fps(prefer_edited_);
      prefer_kept_ = prefer_edited_;
    }
    for (Row& row : rows_) {
      if (row.clear_crashes) {
        visualizer_guard::forget_marks(row.component);
        row.clear_crashes = false;
      }
      if (row.edited == row.kept) {
        continue;
      }
      visualizers::save_choices(row.id, row.edited);
      row.kept = row.edited;
    }
    if (use_edited_ != use_kept_) {
      fb2k::configStore::get()->setConfigGUID(video_settings::kVisualiserKey, use_edited_);
      use_kept_ = use_edited_;
    }
    read_crashes();
    ++revision_;
    if (video_settings::send_picture()) {
      cast_settings_changed();
    }
  }

  void restore_defaults() override {
    prefer_edited_ = true;
    for (Row& row : rows_) {
      row.edited = row.defaults;
      row.clear_crashes = false;
    }
    ++revision_;
  }

 private:
  using Choices = visualizers::Choices;

  struct Row {
    GUID id{};
    std::string name;       // as the element calls itself, shortened (short_name)
    std::string component;  // its DLL's name, lower case (the crash guard's key)
    Choices defaults;
    Choices kept;
    Choices edited;
    visualizer_guard::Marks marks;
    std::optional<VisualizerSummary> last;  // its last cast, as saved when it ended
    bool clear_crashes = false;             // a Clear waiting for Apply
  };

  // What a click does: a plain function, the row it is for and the place clicked (a dropdown
  // opens under it) - not std::function: the places are made again at every painting.
  using Act = void (*)(VisualizersContent& page, std::size_t index, const RECT& place);
  struct Hit {
    RECT place{};
    Act act = nullptr;
    std::size_t index = 0;
  };

  // The columns: their left edges (right edges for the figures), measured once per font.
  struct Columns {
    int icon = 0;
    int name = 0;
    int render = 0;
    int render_width = 0;
    int effort = 0;
    int effort_width = 0;
    int res_right = 0;
    int fps_right = 0;
    int target = 0;
    int target_width = 0;
    int draw_right = 0;
    int enc_right = 0;
    int frame_right = 0;
    int mark_width = 0;    // the mark's dropdown, on the heading row
    int prefer_width = 0;  // Prefer's
  };

  // ---- Reading (when the page opens, and after Apply).

  // Every visualisation element installed but ours (the preview is not something to cast).
  void read_visualizers() {
    service_enum_t<ui_element> all;
    service_ptr_t<ui_element> element;
    while (all.next(element)) {
      if (element->get_subclass() != ui_element_subclass_playback_visualisation) {
        continue;
      }
      const GUID id = element->get_guid();
      std::string component = visualizers::component_of(id);
      if (component == kOwnComponent) {
        continue;
      }
      pfc::string8 name;
      element->get_name(name);
      Row row{.id = id,
              .name = short_name(std::string_view(name.c_str(), name.length())),
              .component = std::move(component),
              .defaults = {},
              .kept = {},
              .edited = {},
              .marks = {},
              .last = visualizers::last_summary(id),
              .clear_crashes = false};
      row.defaults = visualizers::defaults_for(row.component);
      row.kept = visualizers::choices_for(id, row.component);
      row.edited = row.kept;
      rows_.push_back(std::move(row));
    }
    std::ranges::sort(rows_, [](const Row& one, const Row& other) {
      return std::ranges::lexicographical_compare(one.name, other.name, [](char left, char right) {
        const auto lower = [](char letter) {
          return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter - 'A' + 'a') : letter;
        };
        return lower(left) < lower(right);
      });
    });
  }

  void read_crashes() {
    for (Row& row : rows_) {
      row.marks =
          row.component.empty() ? visualizer_guard::Marks{} : visualizer_guard::marks_of(row.component);
    }
    past_ = visualizer_guard::past_crashes(kPastCrashesShown);
  }

  // ---- What a row shows.

  // The one being cast now: its summary live; else its last cast's; none if never cast.
  [[nodiscard]] const VisualizerSummary* summary_of(const Row& row FOC_LIFETIMEBOUND) const
      FOC_LIFETIMEBOUND {
    if (!status_.encoder.empty() && status_.visualiser_id == row.id) {
      return live_.seconds > 0 ? &live_ : &status_.summary;
    }
    return row.last ? &*row.last : nullptr;
  }

  // The new pictures a second asked of the one being cast, where that is under what its row says
  // (Auto: the cast's rate): Auto's step for a visualizer that draws slower than the frame, the
  // encoder's, a start's - the stride in effect. None for the others, or with the row edited.
  [[nodiscard]] std::optional<std::uint32_t> asked_now(const Row& row) const {
    if (status_.encoder.empty() || status_.visualiser_id != row.id || status_.stride <= 1 || cast_fps_ == 0 ||
        row.edited.fps_target != row.kept.fps_target) {
      return std::nullopt;
    }
    const std::uint32_t now = cast_fps_ / status_.stride;
    const std::uint32_t chosen =
        row.kept.fps_target == 0 ? cast_fps_ : std::min(row.kept.fps_target, cast_fps_);
    return now < chosen ? std::optional(now) : std::nullopt;
  }

  // The FPS cell: the choice, and the rate asked for now where that is under it (asked_now).
  [[nodiscard]] static Line target_text(std::uint32_t chosen, std::optional<std::uint32_t> now) {
    if (chosen == 0) {
      return now ? say("Auto ({})", *now) : say("Auto");
    }
    return now ? say("{} ({})", chosen, *now) : say("{}", chosen);
  }

  // New pictures a second: the one being cast, over its last half minute; the others, over
  // their last cast.
  [[nodiscard]] double achieved_fps(const VisualizerSummary& summary) const {
    if (&summary != &status_.summary && &summary != &live_) {
      return summary.achieved_fps();
    }
    const std::size_t seconds = std::min(status_.new_pictures.size(), kLiveSeconds);
    if (seconds == 0) {
      return 0.0;
    }
    std::uint64_t pictures = 0;
    for (std::size_t ago = 0; ago < seconds; ++ago) {
      pictures += status_.new_pictures.ago(ago);
    }
    return static_cast<double>(pictures) / static_cast<double>(seconds);
  }

  // ---- Fonts, the combo box theme, the columns (made once, again only when they change).

  void prepare_fonts(const Canvas& canvas) {
    if (small_font_ == nullptr || font_for_ != canvas.theme().font) {
      for (HFONT font : {small_font_, table_font_}) {
        if (font != nullptr) {
          DeleteObject(font);
        }
      }
      constexpr int kTablePoints = 1;  // the table: a point under the page's text (every column fits)
      constexpr int kSmallPoints = 3;  // decimals, sizes: two under the table's
      table_font_ = canvas.font_under(kTablePoints);
      small_font_ = canvas.font_under(kSmallPoints);
      font_for_ = canvas.theme().font;
      measured_ = false;
    }
    if (!measured_ || measured_right_ != canvas.right()) {
      measure(canvas);
    }
  }

  void open_combo_theme() {
    const bool dark = ui_config_manager::g_is_dark_mode();
    if (combo_opened_ && dark == combo_dark_) {
      return;
    }
    if (combo_theme_ != nullptr) {
      CloseThemeData(combo_theme_);
    }
    combo_theme_ = OpenThemeData(nullptr, dark ? L"DarkMode_CFD::Combobox" : L"Combobox");
    combo_dark_ = dark;
    combo_opened_ = true;
  }

  [[nodiscard]] static int text_width(HDC dc, std::string_view text) {
    const WideLine words(text);
    return static_cast<int>(controls::text_size(dc, words.view()).cx);
  }

  [[nodiscard]] static int widest(HDC dc, std::span<const std::string_view> texts) {
    int most = 0;
    for (const std::string_view text : texts) {
      most = std::max(most, text_width(dc, text));
    }
    return most;
  }

  void measure(const Canvas& canvas) {
    HDC dc = canvas.dc();
    HGDIOBJ page_font = SelectObject(dc, table_font_);
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    const int line = static_cast<int>(metrics.tmHeight);
    row_height_ = line + (line / 2);
    chevron_ = std::max(GetSystemMetrics(SM_CXVSCROLL), line / 2);
    const int pad = 2 * kComboInset;  // a dropdown's text: its inset each side
    const int gap = controls::kGap;
    const int figure =
        text_width(dc, "00") + small_width(dc, ".00");  // a figure, "16.98" (a rare 145.20 reaches left)
    const int res = text_width(dc, "3600x1280");
    int names = text_width(dc, "Visualizer");
    for (const Row& row : rows_) {
      names = std::max(names, text_width(dc, row.name));
    }
    constexpr std::array<std::string_view, 3> kEfforts{"Faster *", "Balanced *", "Better *"};
    constexpr std::array<std::string_view, 6> kTargetTexts{"Auto", "Auto (30)", "60", "30", "20", "15"};
    Columns at;
    at.icon = canvas.left() - GetSystemMetrics(SM_CXSMICON) - 2;
    at.name = canvas.left();
    at.render = at.name + names + gap;
    at.render_width = widest(dc, kRenderNames) + pad + chevron_;
    at.effort = at.render + at.render_width + gap;
    at.effort_width = widest(dc, kEfforts) + pad + chevron_;
    at.res_right = at.effort + at.effort_width + gap + res;
    at.fps_right = at.res_right + gap + text_width(dc, "60") + small_width(dc, ".00");
    at.target = at.fps_right + gap;
    at.target_width = widest(dc, kTargetTexts) + pad + chevron_;
    at.draw_right = at.target + at.target_width + gap + figure;
    at.enc_right = at.draw_right + gap + figure;
    at.frame_right = at.enc_right + gap + figure;
    at.mark_width = widest(dc, kMarkNames) + pad + chevron_;
    at.prefer_width = widest(dc, kPrefer) + pad + chevron_;
    spread(at, canvas.right());
    columns_ = at;
    measured_ = true;
    measured_right_ = canvas.right();
    SelectObject(dc, page_font);
  }

  // What is left of the page's width shared out between the columns' eight gaps, the last
  // column at the right edge (none: as measured).
  static void spread(Columns& at, int right) {
    constexpr int kGaps = 8;
    const int extra = (right - at.frame_right) / kGaps;
    if (extra <= 0) {
      return;
    }
    at.render += extra;
    at.effort += 2 * extra;
    at.res_right += 3 * extra;
    at.fps_right += 4 * extra;
    at.target += 5 * extra;
    at.draw_right += 6 * extra;
    at.enc_right += 7 * extra;
    at.frame_right += kGaps * extra;
  }

  [[nodiscard]] int small_width(HDC dc, std::string_view text) const {
    HGDIOBJ normal = SelectObject(dc, small_font_);
    const int width = text_width(dc, text);
    SelectObject(dc, normal);
    return width;
  }

  // ---- Painting.

  static constexpr int kRowGap = 2;
  static constexpr int kComboInset = 4;  // a dropdown's text from its left edge (and room before its button)

  // Text in a cell from `left` to `right`, on the row at `top`, vertically centred.
  void cell(const Canvas& canvas, int left, int right, int top, std::string_view text, COLORREF colour,
            UINT align = DT_LEFT) const {
    const WideLine words(text);
    SetTextColor(canvas.dc(), colour);
    const RECT place{left, top, right, top + row_height_};
    draw_line(canvas.dc(), words.data(), words.size(), place,
              DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | align);
  }

  // A figure right-aligned at `right`: its whole part in the page's font, ".dd" smaller, in the
  // same colour, on one baseline; "-" when there is none.
  void figure(const Canvas& canvas, int right, int top, std::optional<double> value, COLORREF colour) const {
    HDC dc = canvas.dc();
    if (!value) {
      cell(canvas, right - text_width(dc, "-"), right, top, "-", canvas.theme().dim);
      return;
    }
    // (A hundred and more: whole - "152" is as wide as "16.98" - so the columns stay apart.)
    constexpr double kHundredths = 100.0;
    constexpr double kWholeFrom = 99.995;
    const bool whole_only = *value >= kWholeFrom;
    const auto hundredths = static_cast<std::uint64_t>(std::llround(*value * kHundredths));
    const Line whole("{}", whole_only ? static_cast<std::uint64_t>(std::llround(*value)) : hundredths / 100);
    const Line fraction = whole_only ? Line() : Line(".{:02}", hundredths % 100);
    const WideLine whole_words(whole.view());
    const WideLine fraction_words(fraction.view());
    const int fraction_width = small_width(dc, fraction.view());
    const int whole_width = text_width(dc, whole.view());
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    const int baseline =
        top + ((row_height_ - static_cast<int>(metrics.tmHeight)) / 2) + static_cast<int>(metrics.tmAscent);
    const UINT old_align = SetTextAlign(dc, TA_BASELINE | TA_LEFT);
    SetTextColor(dc, colour);
    TextOutW(dc, right - fraction_width - whole_width, baseline, whole_words.data(), whole_words.size());
    HGDIOBJ normal = SelectObject(dc, small_font_);
    TextOutW(dc, right - fraction_width, baseline, fraction_words.data(), fraction_words.size());
    SelectObject(dc, normal);
    SetTextAlign(dc, old_align);
  }

  // A dropdown: Windows' combo box face and its button (the theme's; painted if there is none),
  // `text` in it - dim when it follows another setting. Its click does `act` for row `index`.
  void dropdown_at(const Canvas& canvas, int left, int top, int width, std::string_view text, bool dim,
                   Act act, std::size_t index) {
    const RECT place{left, top + 1, left + width, top + row_height_ - 1};
    HDC dc = canvas.dc();
    if (HBITMAP shown = face(dc, width, row_height_ - 2, canvas.theme().background); shown != nullptr) {
      HGDIOBJ before = SelectObject(faces_dc_, shown);
      BitBlt(dc, place.left, place.top, width, row_height_ - 2, faces_dc_, 0, 0, SRCCOPY);
      SelectObject(faces_dc_, before);
    } else {
      fill(dc, place, canvas.theme().track);
    }
    RECT room = place;
    room.left += kComboInset;
    room.right -= chevron_;
    const WideLine words(text);
    SetTextColor(dc, dim ? canvas.theme().dim : canvas.theme().text);
    draw_line(dc, words.data(), words.size(), room,
              DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    add_hit(Hit{.place = place, .act = act, .index = index});
  }

  // Windows' combo box face, `width` x `height` on `background`, with its button: drawn by the
  // theme the first time and copied after (the theme's drawing was a quarter of the page's
  // painting: 32 faces a paint, 2026-12-07); drawn again when the theme, the background or the
  // height changes. None without a theme.
  [[nodiscard]] HBITMAP face(HDC dc, int width, int height, COLORREF background) {
    if (combo_theme_ == nullptr || width <= 0 || height <= 0) {
      return nullptr;
    }
    if (faces_dc_ == nullptr) {
      faces_dc_ = CreateCompatibleDC(dc);
      if (faces_dc_ == nullptr) {
        return nullptr;
      }
    }
    if (faces_height_ != height || faces_background_ != background || faces_dark_ != combo_dark_) {
      let_go_faces();
      faces_height_ = height;
      faces_background_ = background;
      faces_dark_ = combo_dark_;
    }
    Face* empty = nullptr;
    for (Face& kept : faces_) {
      if (kept.bitmap != nullptr && kept.width == width) {
        return kept.bitmap;
      }
      if (kept.bitmap == nullptr && empty == nullptr) {
        empty = &kept;
      }
    }
    if (empty == nullptr) {  // (more widths than kept: start again)
      let_go_faces();
      empty = faces_.data();
    }
    HBITMAP bitmap = CreateCompatibleBitmap(dc, width, height);
    if (bitmap == nullptr) {
      return nullptr;
    }
    HGDIOBJ before = SelectObject(faces_dc_, bitmap);
    const RECT all{0, 0, width, height};
    fill(faces_dc_, all, background);
    DrawThemeBackground(combo_theme_, faces_dc_, CP_READONLY, CBRO_NORMAL, &all, nullptr);
    const RECT button{width - chevron_, 0, width, height};
    DrawThemeBackground(combo_theme_, faces_dc_, CP_DROPDOWNBUTTONRIGHT, CBXSR_NORMAL, &button, nullptr);
    SelectObject(faces_dc_, before);
    *empty = Face{.bitmap = bitmap, .width = width};
    return bitmap;
  }

  void let_go_faces() noexcept {
    for (Face& kept : faces_) {
      if (kept.bitmap != nullptr) {
        DeleteObject(kept.bitmap);
      }
      kept = Face{};
    }
  }

  // A group's heading from `left` to `right` on the half line at the top: its name centred on a
  // rule in the track's colour.
  void group(const Canvas& canvas, int left, int right, std::string_view name) const {
    HDC dc = canvas.dc();
    HGDIOBJ before = SelectObject(dc, small_font_);
    const int top = canvas.top();
    const int gap = canvas.line() / 4;
    const int label = text_width(dc, name);
    const int label_left = ((left + right) - label) / 2;
    const int rule_y = top + (row_height_ / 2);
    for (const auto& [from, to] :
         {std::pair{left, label_left - gap}, std::pair{label_left + label + gap, right}}) {
      if (to > from) {
        fill(dc, RECT{from, rule_y, to, rule_y + 1}, canvas.theme().track);
      }
    }
    cell(canvas, label_left, label_left + label, top, name, canvas.theme().dim);
    SelectObject(dc, before);
  }

  // On the heading row: Prefer (kept until Apply) at the left; the mark the timings are at
  // (taken at once) just left of the groups, over Res.
  void heading_controls(const Canvas& canvas) {
    HDC dc = canvas.dc();
    const int top = canvas.top();
    const Line label("Prefer");
    cell(canvas, canvas.left(), canvas.right(), top, label, canvas.theme().dim);
    const int left = canvas.left() + text_width(dc, label.view()) + (canvas.line() / 2);
    dropdown_at(canvas, left, top, columns_.prefer_width, kPrefer.at(prefer_edited_ ? 0 : 1), false,
                &pick_prefer, 0);
    dropdown_at(canvas, columns_.res_right - columns_.mark_width, top, columns_.mark_width,
                kMarkNames.at(mark_), false, &pick_mark, 0);
  }

  // When it falls behind with Render and the target both Auto: which gives way.
  static void pick_prefer(VisualizersContent& page, std::size_t /*row*/, const RECT& place) {
    if (const auto picked = pick(place, kPrefer, page.prefer_edited_ ? 0 : 1); picked) {
      page.prefer_edited_ = *picked == 0;
    }
  }

  // The mark the timings are at: taken at once, and kept.
  static void pick_mark(VisualizersContent& page, std::size_t /*row*/, const RECT& place) {
    if (const auto picked = pick(place, kMarkNames, page.mark_); picked) {
      page.mark_ = *picked;
      fb2k::configStore::get()->setConfigInt(kMarkKey, static_cast<std::int64_t>(*picked));
    }
  }

  // A popup menu under `place` (the page window's coordinates) listing `options`, `chosen`
  // checked: the one picked, if any. Opened by the user's click; nothing applies until Apply.
  [[nodiscard]] static std::optional<std::size_t> pick(const RECT& place,
                                                       std::span<const std::string_view> options,
                                                       std::size_t chosen) {
    HWND owner = GetFocus();  // (the page: it took the focus with the click)
    HMENU menu = CreatePopupMenu();
    if (owner == nullptr || menu == nullptr) {
      return std::nullopt;
    }
    for (std::size_t index = 0; index < options.size(); ++index) {
      const WideLine name(options[index]);
      AppendMenuW(menu, MF_STRING | (index == chosen ? MF_CHECKED : 0U), index + 1,
                  std::wstring(name.view()).c_str());
    }
    POINT under{.x = place.left, .y = place.bottom};
    ClientToScreen(owner, &under);
    const UINT picked = static_cast<UINT>(
        TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, under.x, under.y, 0, owner, nullptr));
    DestroyMenu(menu);
    if (picked == 0) {
      return std::nullopt;
    }
    return static_cast<std::size_t>(picked - 1);
  }

  void table(Canvas& canvas) {
    HGDIOBJ page_font = SelectObject(canvas.dc(), table_font_);
    table_rows(canvas);
    SelectObject(canvas.dc(), page_font);
  }

  void table_rows(Canvas& canvas) {
    const Columns& at = columns_;
    // The heading row: Prefer at the left, the mark the timings are at, then the figures'
    // groups - a rule with the group's name on it.
    heading_controls(canvas);
    group(canvas, at.res_right + controls::kGap, at.target + at.target_width, "per second");
    group(canvas, at.target + at.target_width + controls::kGap, at.frame_right, "ms");
    canvas.advance(row_height_);
    const int top = canvas.top();
    const COLORREF dim = canvas.theme().dim;
    cell(canvas, at.name, at.render, top, "Visualizer", dim);
    cell(canvas, at.render, at.effort, top, "Render", dim);
    cell(canvas, at.effort, at.res_right, top, "Enc. effort", dim);
    // (The figures' headings in the small font: as wide as their figures.)
    HGDIOBJ table_font = SelectObject(canvas.dc(), small_font_);
    cell(canvas, at.effort + at.effort_width, at.res_right, top, "Res.", dim, DT_RIGHT);
    cell(canvas, at.res_right, at.fps_right, top, "FPS", dim, DT_RIGHT);
    cell(canvas, at.target, at.target + at.target_width, top, "(target)", dim);
    cell(canvas, at.target + at.target_width, at.draw_right, top, "Draw", dim, DT_RIGHT);
    cell(canvas, at.draw_right, at.enc_right, top, "Enc", dim, DT_RIGHT);
    cell(canvas, at.enc_right, at.frame_right, top, "Frame", dim, DT_RIGHT);
    SelectObject(canvas.dc(), table_font);
    canvas.advance(row_height_ + kRowGap);
    if (rows_.empty()) {
      canvas.text("No visualizers installed.", true);
      return;
    }
    for (std::size_t index = 0; index < rows_.size(); ++index) {
      if (!part_) {
        row_tops_.push_back(canvas.top());
        if (!status_.encoder.empty() && rows_.at(index).id == status_.visualiser_id) {
          live_row_ = index;
        }
      }
      if (canvas.shown(row_height_)) {
        row(canvas, index);
      }
      canvas.advance(row_height_ + kRowGap);
    }
  }

  void row(const Canvas& canvas, std::size_t index) {
    const Row& visualizer = rows_.at(index);
    const int top = canvas.top();
    const VisualizerSummary* summary = summary_of(visualizer);
    const bool late = summary != nullptr && summary->habitually_late();
    icon(canvas, top, index, visualizer.marks.count != 0 && !visualizer.clear_crashes, late);
    name(canvas, top, index);
    choices(canvas, top, index);
    figures(canvas, top, summary, late);
  }

  void icon(const Canvas& canvas, int top, std::size_t index, bool crashed, bool late) {
    HICON shown = nullptr;
    if (crashed) {
      shown = error_icon_;
    } else if (late) {
      shown = warning_icon_;
    }
    if (shown == nullptr) {
      return;
    }
    const int size = GetSystemMetrics(SM_CXSMICON);
    const int icon_top = top + ((row_height_ - size) / 2);
    DrawIconEx(canvas.dc(), columns_.icon, icon_top, shown, size, size, 0, nullptr, DI_NORMAL);
    add_hit(
        Hit{.place = RECT{columns_.icon, icon_top, columns_.icon + size, icon_top + size},
            .act = [](VisualizersContent& page, std::size_t row,
                      const RECT& place) { page.row_menu(row, POINT{.x = place.left, .y = place.bottom}); },
            .index = index});
  }

  // The name: filled when it is the cast's choice, dim when disabled; a click chooses it.
  void name(const Canvas& canvas, int top, std::size_t index) {
    const Row& visualizer = rows_.at(index);
    HDC dc = canvas.dc();
    const int width = text_width(dc, visualizer.name);
    const int pad = canvas.line() / 4;
    const RECT place{columns_.name - pad, top + 1, columns_.name + width + pad, top + row_height_ - 1};
    const bool chosen = visualizer.id == use_edited_;
    if (chosen) {
      fill(dc, place, canvas.theme().accent);
    } else if (visualizer.id == use_kept_) {  // the one cast now, while another is chosen
      SetDCBrushColor(dc, canvas.theme().accent);
      for (int ring = 0; ring < 2; ++ring) {
        const RECT edge{place.left + ring, place.top + ring, place.right - ring, place.bottom - ring};
        FrameRect(dc, &edge, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
      }
    }
    COLORREF colour = canvas.theme().text;
    if (chosen) {
      colour = canvas.theme().background;
    } else if (visualizer.edited.disabled) {
      colour = canvas.theme().dim;
    }
    cell(canvas, columns_.name, columns_.render, top, visualizer.name, colour);
    if (!visualizer.edited.disabled) {
      add_hit(Hit{.place = place, .act = &choose, .index = index});
    }
  }

  // A click target, kept from a whole painting (a part painted leaves them as they were).
  void add_hit(const Hit& hit) {
    if (!part_) {
      hits_.push_back(hit);
    }
  }

  // A click on a visualizer's name: the cast's choice from Apply (a double click: at once).
  static void choose(VisualizersContent& page, std::size_t row, const RECT& /*place*/) {
    page.use_edited_ = page.rows_.at(row).id;
  }

  void choices(const Canvas& canvas, int top, std::size_t index) {
    const Row& visualizer = rows_.at(index);
    const Choices& edited = visualizer.edited;
    const auto render_at = [](VisualizerSize size) {
      return static_cast<std::size_t>(std::ranges::find(kRenderSizes, size) - kRenderSizes.begin());
    };
    dropdown_at(
        canvas, columns_.render, top, columns_.render_width, kRenderNames.at(render_at(edited.size)),
        edited.size == VisualizerSize::Auto,
        [](VisualizersContent& page, std::size_t row, const RECT& place) {
          VisualizerSize& size = page.rows_.at(row).edited.size;
          const auto chosen =
              static_cast<std::size_t>(std::ranges::find(kRenderSizes, size) - kRenderSizes.begin());
          if (const auto picked = pick(place, kRenderNames, chosen); picked) {
            size = kRenderSizes.at(*picked);
          }
        },
        index);
    const bool own_default =
        edited.speed == visualizer.defaults.speed && edited.speed != VisualizerSpeed::AsCodec;
    dropdown_at(
        canvas, columns_.effort, top, columns_.effort_width,
        edited.speed == VisualizerSpeed::AsCodec
            ? say("{}", kCodecSpeedNames.at(static_cast<std::size_t>(codec_speed_)))
            : say("{}{}", speed_name(edited.speed), own_default ? " *" : ""),
        edited.speed == VisualizerSpeed::AsCodec,
        [](VisualizersContent& page, std::size_t row, const RECT& place) {
          const Line codec("Codec ({})", kCodecSpeedNames.at(static_cast<std::size_t>(page.codec_speed_)));
          const std::array<std::string_view, video::kVisualizerSpeeds> names{codec.view(), "Faster",
                                                                             "Balanced", "Better"};
          VisualizerSpeed& speed = page.rows_.at(row).edited.speed;
          if (const auto picked = pick(place, names, static_cast<std::size_t>(speed)); picked) {
            speed = static_cast<VisualizerSpeed>(*picked);
          }
        },
        index);
    const std::optional<std::uint32_t> now = asked_now(visualizer);
    const Line target = target_text(edited.fps_target, now);
    dropdown_at(
        canvas, columns_.target, top, columns_.target_width, target, edited.fps_target == 0,
        [](VisualizersContent& page, std::size_t row, const RECT& place) {
          const Line cast("{} (the cast's rate)", page.cast_fps_);
          const std::array<std::string_view, 5> names{"Auto", cast.view(), "30", "20", "15"};
          const std::array<std::uint32_t, 5> values{0, page.cast_fps_, kLowerTargets.at(0),
                                                    kLowerTargets.at(1), kLowerTargets.at(2)};
          std::uint32_t& chosen = page.rows_.at(row).edited.fps_target;
          const auto at = static_cast<std::size_t>(std::ranges::find(values, chosen) - values.begin());
          if (const auto picked = pick(place, names, at); picked) {
            chosen = values.at(*picked);
          }
        },
        index);
  }

  void figures(const Canvas& canvas, int top, const VisualizerSummary* summary, bool late) {
    const COLORREF text = canvas.theme().text;
    const COLORREF warn = late_colour();
    if (summary == nullptr || summary->width == 0) {
      cell(canvas, columns_.effort + columns_.effort_width, columns_.res_right, top, "-", canvas.theme().dim,
           DT_RIGHT);
      for (const int right :
           {columns_.fps_right, columns_.draw_right, columns_.enc_right, columns_.frame_right}) {
        figure(canvas, right, top, std::nullopt, text);
      }
      return;
    }
    cell(canvas, columns_.effort + columns_.effort_width, columns_.res_right, top,
         say("{}x{}", summary->width, summary->height), text, DT_RIGHT);
    figure(canvas, columns_.fps_right, top, achieved_fps(*summary), late ? warn : text);
    const std::size_t at = kMarkAt.at(mark_);
    const auto ms = [at](const VisualizerSummary::Marks& marks) -> std::optional<double> {
      constexpr double kMicrosPerMilli = 1000.0;
      return marks.at(at) == 0 ? std::nullopt : std::optional<double>(marks.at(at) / kMicrosPerMilli);
    };
    figure(canvas, columns_.draw_right, top, ms(summary->draw), text);
    figure(canvas, columns_.enc_right, top, ms(summary->encoder), text);
    figure(canvas, columns_.frame_right, top, ms(summary->frame), late ? warn : text);
  }

  // Amber for figures that fall short, readable on the page's background.
  [[nodiscard]] COLORREF late_colour() const {
    constexpr COLORREF kOnDark = RGB(240, 196, 40);
    constexpr COLORREF kOnLight = RGB(176, 120, 0);
    return combo_dark_ ? kOnDark : kOnLight;
  }

  // The newest crash reports kept, with the folder a click away on their heading.
  void past(Canvas& canvas) {
    canvas.advance(controls::kGap);
    const int top = canvas.top();
    cell(canvas, canvas.left(), canvas.right(), top, "Past crashes", canvas.theme().text);
    constexpr std::string_view kShow = "Show folder";
    const int width = text_width(canvas.dc(), kShow) + canvas.line();
    const RECT place{canvas.right() - width, top, canvas.right(), top + row_height_};
    controls::pill(canvas, place, WideLine(kShow).view(), false, true);
    add_hit(Hit{.place = place,
                .act = [](VisualizersContent& /*page*/, std::size_t /*row*/,
                          const RECT& /*place*/) { show_crash_folder(); },
                .index = 0});
    canvas.advance(row_height_ + kRowGap);
    if (past_.empty()) {
      canvas.text("none", true);
    }
    for (const visualizer_guard::PastCrash& crash : past_) {
      canvas.text(say("{}   {}   {}", local_time(crash.written),
                      crash.component.empty() ? std::string_view("?") : std::string_view(crash.component),
                      crash.report),
                  true);
    }
  }

  static void show_crash_folder() {
    const std::wstring folder = visualizer_guard::crashes_folder();
    CreateDirectoryW(folder.c_str(), nullptr);
    (void)ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  }

  // ---- The row's menu (a right click, or a click on its icon): what is known of it, and what
  // can be done with it. Made when opened.

  enum class MenuItem : std::uint8_t {
    None,
    Cast,
    ResetRow,
    Disable,
    ClearCrashes,
    OpenReport,
    ShowFolder,
    Configure,
    // Its place in the picture (visualizers::Place, in its order).
    PlaceAsLayout,
    PlaceOwn,
    PlaceWhole
  };
  [[nodiscard]] static UINT item(MenuItem which) noexcept { return static_cast<UINT>(which); }

  static void add_info(HMENU menu, std::string_view text) {
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, std::wstring(WideLine(text).view()).c_str());
  }

  // Why it gave fewer pictures, where its last cast knew (answer_watch.h; the copy's read-back reasons).
  static void add_why(HMENU menu, const VisualizerSummary& summary) {
    if (summary.own_pace()) {
      add_info(menu, Line("Its own pace: declined {}% of the frames asked · its frame rate setting",
                          summary.declined_percent()));
    }
    if (summary.no_answer()) {
      add_info(menu, Line("No picture for {}% of the frames asked · not a setting of its own",
                          summary.unanswered_percent()));
    }
    if (summary.refused == 1) {
      add_info(menu, Line("Read back: drew on the {} card, not the encoder's",
                          video::route::vendor_name(summary.drawn_vendor)));
    } else if (summary.refused == 2) {
      add_info(menu, "Read back: its graphics device cannot share pictures");
    }
  }

  void row_menu(std::size_t index, POINT where) {
    Row& visualizer = rows_.at(index);
    HWND owner = GetFocus();
    HMENU menu = CreatePopupMenu();
    if (owner == nullptr || menu == nullptr) {
      return;
    }
    const VisualizerSummary* summary = summary_of(visualizer);
    const std::string_view route = summary != nullptr ? route_word(summary->route) : std::string_view();
    add_info(menu, route.empty() ? std::string_view(visualizer.component)
                                 : std::string_view(Line("{} · draws with {}", visualizer.component, route)));
    if (visualizer.marks.count != 0) {
      add_info(menu,
               Line("Crashed {} time{} in a row{}{}{}", visualizer.marks.count,
                    visualizer.marks.count == 1 ? "" : "s", visualizer.marks.settings.empty() ? "" : " at ",
                    visualizer.marks.settings, visualizer.marks.held ? " · paused there for a day" : ""));
    }
    if (summary != nullptr && summary->habitually_late()) {
      add_info(menu, Line("Short of {}/s in {}% of its seconds", summary->target_fps,
                          (summary->late_seconds * 100) / std::max(summary->seconds, 1U)));
    }
    if (summary != nullptr) {
      add_why(menu, *summary);
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu,
                MF_STRING | (visualizer.id == use_edited_ ? MF_CHECKED : 0U) |
                    (visualizer.edited.disabled ? MF_GRAYED : 0U),
                item(MenuItem::Cast), L"Cast this");
    AppendMenuW(menu, MF_STRING, item(MenuItem::ResetRow), L"Reset row");
    AppendMenuW(menu, MF_STRING | (visualizer.edited.disabled ? MF_CHECKED : 0U), item(MenuItem::Disable),
                L"Disabled");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    // Its place in the picture: the layout's (Render > Layout, Visualizer), or its own.
    const auto place = [&](MenuItem which, visualizers::Place is, const wchar_t* name) {
      AppendMenuW(menu, MF_STRING | (visualizer.edited.place == is ? MF_CHECKED : 0U), item(which), name);
    };
    place(MenuItem::PlaceAsLayout, visualizers::Place::AsLayout, L"Place: as the layout");
    place(MenuItem::PlaceOwn, visualizers::Place::Own, L"Place: own area");
    place(MenuItem::PlaceWhole, visualizers::Place::Whole, L"Place: whole picture");
    CheckMenuRadioItem(menu, item(MenuItem::PlaceAsLayout), item(MenuItem::PlaceWhole),
                       item(MenuItem::PlaceAsLayout) + static_cast<UINT>(visualizer.edited.place),
                       MF_BYCOMMAND);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const bool crashed = visualizer.marks.count != 0;
    AppendMenuW(menu, MF_STRING | (crashed ? 0U : MF_GRAYED) | (visualizer.clear_crashes ? MF_CHECKED : 0U),
                item(MenuItem::ClearCrashes), L"Clear crashes");
    AppendMenuW(menu, MF_STRING | (crashed ? 0U : MF_GRAYED), item(MenuItem::OpenReport),
                L"Open the last report");
    AppendMenuW(menu, MF_STRING, item(MenuItem::ShowFolder), L"Show the crash folder");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | MF_GRAYED, item(MenuItem::Configure), L"Configure... (later)");
    ClientToScreen(owner, &where);
    const UINT picked = static_cast<UINT>(
        TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, where.x, where.y, 0, owner, nullptr));
    DestroyMenu(menu);
    act_on(visualizer, static_cast<MenuItem>(picked));
  }

  void act_on(Row& visualizer, MenuItem picked) {
    switch (picked) {
      case MenuItem::Cast:
        use_edited_ = visualizer.id;
        break;
      case MenuItem::ResetRow:
        visualizer.edited = visualizer.defaults;
        break;
      case MenuItem::Disable:
        visualizer.edited.disabled = !visualizer.edited.disabled;
        if (visualizer.edited.disabled && use_edited_ == visualizer.id) {
          use_edited_ = use_kept_ == visualizer.id ? GUID{} : use_kept_;
        }
        break;
      case MenuItem::ClearCrashes:
        visualizer.clear_crashes = !visualizer.clear_crashes;
        break;
      case MenuItem::PlaceAsLayout:
        visualizer.edited.place = visualizers::Place::AsLayout;
        break;
      case MenuItem::PlaceOwn:
        visualizer.edited.place = visualizers::Place::Own;
        break;
      case MenuItem::PlaceWhole:
        visualizer.edited.place = visualizers::Place::Whole;
        break;
      case MenuItem::OpenReport: {
        const std::wstring report = visualizer_guard::crashes_folder() + L"\\" +
                                    std::wstring(WideLine(visualizer.component).view()) + L"-" +
                                    std::wstring(WideLine(visualizer.marks.report).view()) + L".txt";
        (void)ShellExecuteW(nullptr, L"open", report.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
      }
      case MenuItem::ShowFolder:
        show_crash_folder();
        break;
      case MenuItem::None:
      case MenuItem::Configure:
        break;
    }
  }

  std::vector<Row> rows_;
  std::vector<visualizer_guard::PastCrash> past_;
  std::vector<Hit> hits_;
  std::vector<int> row_tops_;  // each row's top as last painted (a right click finds its row)
  VideoStatus status_;         // the board's, kept from one painting to the next (its room reused)
  VisualizerSummary live_{};   // the cast visualizer's live figures (VideoBoard::live), kept
  using Clock = std::chrono::steady_clock;
  static constexpr std::size_t kNoRow = SIZE_MAX;
  static constexpr std::chrono::milliseconds kRowBudget{4};  // painting the live row, at most
  static constexpr std::chrono::seconds kSlowFor{30};        // then once a second, this long
  std::array<Rows, 1> live_rows_{};                          // what changed_rows answers with
  std::size_t live_row_ = kNoRow;                            // the row being cast, as last painted whole
  std::uint64_t painted_version_ = 0;                        // page_version() at the last whole painting
  std::uint64_t live_painted_ = 0;                           // the live figures' version last painted
  Clock::time_point slow_until_;                             // until when the live row goes once a second
  int area_top_ = 0;   // the content's top at the last whole painting (rows: from it)
  bool part_ = false;  // this painting is of a part only
  Columns columns_;
  GUID use_kept_{};
  GUID use_edited_{};
  bool prefer_kept_ = true;  // falling behind: FPS kept (the size gives way), or resolution
  bool prefer_edited_ = true;
  std::uint64_t revision_ = 0;
  HTHEME combo_theme_ = nullptr;  // (open_combo_theme)
  // The combo box faces drawn (face): one per width - Render, Enc. effort, (target), the mark,
  // Prefer - and a spare.
  struct Face {
    HBITMAP bitmap = nullptr;
    int width = 0;
  };
  static constexpr std::size_t kFaces = 6;
  std::array<Face, kFaces> faces_{};
  HDC faces_dc_ = nullptr;  // where they are drawn, and copied from
  COLORREF faces_background_ = 0;
  int faces_height_ = 0;
  HICON error_icon_ = nullptr;  // Windows' own (stock_icon), made once
  HICON warning_icon_ = nullptr;
  HFONT small_font_ = nullptr;  // the figures' decimals and Res. (prepare_fonts)
  HFONT table_font_ = nullptr;  // the table's text, a point under the page's
  HFONT font_for_ = nullptr;    // the page's font it was made from
  std::size_t mark_ = kDefaultMark;
  settings::PictureSpeed codec_speed_ = settings::PictureSpeed::Faster;
  std::uint32_t cast_fps_ = 0;
  int row_height_ = 0;
  int chevron_ = 0;
  bool measured_ = false;
  int measured_right_ = 0;  // the page's right edge the columns were spread to
  bool combo_dark_ = false;
  bool faces_dark_ = false;
  bool combo_opened_ = false;
};

class VisualizersPage : public preferences_page_v3 {
 public:
  const char* get_name() override { return "Visualizers"; }
  GUID get_guid() override { return pages::kVisualizersPage; }
  GUID get_parent_guid() override { return pages::kRenderPage; }
  preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent,
                                             preferences_page_callback::ptr callback) override {
    return fb2k::service_new<LivePageInstance>(parent, std::make_shared<VisualizersContent>(),
                                               std::move(callback), get_name());
  }
};

preferences_page_factory_t<VisualizersPage> g_visualizers_page;

}  // namespace
}  // namespace foc
