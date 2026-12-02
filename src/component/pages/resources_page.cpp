// Preferences > Output > Chromecast > Debug > Resources: what of ours exists right now,
// part by part and why; the last minute as lanes over one time axis - each part's state,
// and under them, on the same axis, what the process took (so that a step in memory
// stands under the change that made it); the waits that decide when a part is let go,
// to change while it runs; and every change as it happened.
//
// The record is core/diagnostics/holdings.h and is kept whether or not the page is open
// (it costs nothing: parts write to it when they change). The process's figures are
// read here, once a second, only while the page is open: their rows begin when it opens.
#include <SDK/foobar2000.h>

#include <Psapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "charts.h"
#include "component/session/session_keeper.h"
#include "component/settings.h"
#include "component/video/picture_keeper.h"
#include "component/video/video_settings.h"
#include "controls.h"
#include "core/diagnostics/holdings.h"
#include "core/diagnostics/resource_ledger.h"
#include "core/timing/delays.h"
#include "live_page.h"
#include "page_ids.h"

namespace foc {
namespace {

using holdings::Clock;
using std::chrono::milliseconds;
using std::chrono::seconds;

constexpr seconds kWindow{60};          // the lanes' and the rows' time axis
constexpr std::size_t kSamples = 60;    // one a second
constexpr std::size_t kChangesShown = 30;
constexpr double kMegabyte = 1024.0 * 1024.0;

// What the process took in a second (read while the page is open).
struct Sample {
  Clock::time_point at;
  double processor_percent = 0.0;  // of one processor
  double private_mb = 0.0;
  double handles = 0.0;
};

std::uint64_t ticks(const FILETIME& time) noexcept {
  constexpr unsigned kHighShift = 32;
  return (static_cast<std::uint64_t>(time.dwHighDateTime) << kHighShift) | time.dwLowDateTime;
}

// The process's processor time so far, in 100 ns.
std::uint64_t processor_ticks() noexcept {
  FILETIME created{};
  FILETIME exited{};
  FILETIME kernel{};
  FILETIME user{};
  if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user) == 0) {
    return 0;
  }
  return ticks(kernel) + ticks(user);
}

std::string ago(Clock::time_point then, Clock::time_point now) {
  constexpr std::int64_t kMsPerSecond = 1000;
  constexpr std::int64_t kSecondsPerMinute = 60;
  const std::int64_t ms = std::chrono::duration_cast<milliseconds>(now - then).count();
  if (ms < kMsPerSecond * kSecondsPerMinute) {
    return std::format("{:.1f} s", static_cast<double>(ms) / static_cast<double>(kMsPerSecond));
  }
  return std::format("{} min", ms / (kMsPerSecond * kSecondsPerMinute));
}

COLORREF shade(const Theme& theme, holdings::State state) {
  constexpr int kKeptShare = 40;
  switch (state) {
    case holdings::State::InUse:
      return theme.accent;
    case holdings::State::Kept:
      return blend(theme.accent, theme.background, kKeptShare);
    case holdings::State::SettingUp:
    case holdings::State::LettingGo:
      return theme.dim;
    case holdings::State::None:
      break;
  }
  return theme.track;
}

class ResourcesContent : public PageContent {
 public:
  int draw(HDC dc, const RECT& area) override {
    const Theme theme = current_theme();
    fill(dc, area, theme.background);
    HGDIOBJ old_font = SelectObject(dc, theme.font);
    Canvas canvas(dc, area, theme);
    hits_.clear();
    const Clock::time_point now = Clock::now();
    sample(now);
    const holdings::Snapshot book = holdings::snapshot();
    signals(canvas);
    parts(canvas, book, now);
    lanes(canvas, book, now);
    waits(canvas);
    changes(canvas, book, now);
    SelectObject(dc, old_font);
    return canvas.height(area);
  }

  bool click(POINT where) override {
    for (const Hit& hit : hits_) {
      if (PtInRect(&hit.place, where) != FALSE) {
        hit.step();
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
    return static_cast<t_uint32>(preferences_state::dark_mode_supported) |
           static_cast<t_uint32>(preferences_state::resettable);
  }

  void restore_defaults() override {
    for (std::size_t index = 0; index < delays::kDelays; ++index) {
      const auto delay = static_cast<delays::Delay>(index);
      settings::save_delay(delay, delays::about(delay).usual);
    }
    PictureKeeper::instance().delays_changed();
    SessionKeeper::instance().delays_changed();
  }

 private:
  struct Hit {
    RECT place{};
    std::function<void()> step;
  };

  // Once a second at most (the page is also drawn for a click or a scroll).
  void sample(Clock::time_point now) {
    constexpr milliseconds kEvery{900};
    constexpr double kTicksPerSecond = 1e7;
    constexpr double kPercent = 100.0;
    if (!samples_.empty() && now - samples_.back().at < kEvery) {
      return;
    }
    Sample next{.at = now};
    const std::uint64_t spent = processor_ticks();
    if (!samples_.empty() && spent >= last_ticks_) {
      const double took = std::chrono::duration<double>(now - samples_.back().at).count();
      next.processor_percent =
          took > 0.0 ? (static_cast<double>(spent - last_ticks_) / kTicksPerSecond / took) * kPercent : 0.0;
    }
    last_ticks_ = spent;
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the extended form of the same structure
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
                             sizeof(memory)) != 0) {
      next.private_mb = static_cast<double>(memory.PrivateUsage) / kMegabyte;
    }
    DWORD handles = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handles);
    next.handles = static_cast<double>(handles);
    samples_.push_back(next);
    if (samples_.size() > kSamples) {
      samples_.pop_front();
    }
  }

  // What the waits and the priming go by, as it is now.
  static void signals(Canvas& canvas) {
    const bool ours = chromecast_output_selected();
    const playback_control::ptr playback = playback_control::get();
    std::string_view playing = "stopped";
    if (playback->is_playing()) {
      playing = playback->is_paused() ? "paused" : "playing";
    }
    std::string_view picture = "wanted";
    if (!video_settings::send_picture()) {
      picture = "switched off";
    } else if (fb2k::configStore::get()->getConfigGUID(video_settings::kVisualiserKey) == pfc::guid_null) {
      picture = "no visualizer chosen";
    }
    canvas.text(std::format("Output: {}   Playback: {}   Picture: {}", ours ? "Chromecast" : "another", playing,
                            picture));
    canvas.text(std::format("Objects of ours held now: {}", resources::text()), true);
  }

  static void parts(Canvas& canvas, const holdings::Snapshot& book, Clock::time_point now) {
    canvas.heading("Parts");
    for (std::size_t index = 0; index < holdings::kParts; ++index) {
      const holdings::Row& row = book.rows.at(index);
      std::string why = row.why;
      if (row.until) {
        if (!why.empty()) {
          why += "; ";
        }
        why += *row.until > now ? std::format("let go in {}", ago(now, *row.until)) : std::string("let go now");
      }
      // Name, state, how long in it, and - with the rest of the row to itself - why.
      constexpr int kStateLines = 6;
      constexpr int kForLines = 5;
      const bool none = row.state == holdings::State::None;
      const bool never = row.since == Clock::time_point{};
      controls::label(canvas, holdings::name(static_cast<holdings::Part>(index)), !none);
      int left = canvas.left() + (canvas.line() * controls::kLabelLines);
      cell(canvas, holdings::name(row.state), left, left + (canvas.line() * kStateLines), none);
      left += canvas.line() * kStateLines;
      cell(canvas, never ? std::string("-") : ago(row.since, now), left, left + (canvas.line() * kForLines), true);
      left += canvas.line() * kForLines;
      cell(canvas, why, left, canvas.right(), true);
      canvas.advance(canvas.line());
    }
  }

  static void cell(const Canvas& canvas, std::string_view words, int left, int right, bool dim) {
    const std::wstring text = wide(words);
    SetTextColor(canvas.dc(), dim ? canvas.theme().dim : canvas.theme().text);
    RECT place{left, canvas.top(), right, canvas.top() + canvas.line()};
    DrawTextW(canvas.dc(), text.c_str(), static_cast<int>(text.size()), &place,
              DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
  }

  // Where `at` falls on the axis from `left` to `right`: kWindow ago at the left, now at
  // the right.
  static int place(Clock::time_point at, Clock::time_point now, int left, int right) {
    const double back = std::chrono::duration<double>(now - at).count();
    const double share = 1.0 - std::clamp(back / static_cast<double>(kWindow.count()), 0.0, 1.0);
    return left + static_cast<int>(share * static_cast<double>(right - left));
  }

  // One part's states over the window: the strip in the state it was in before the
  // window's first change, then from each change on in the state it changed to.
  static void lane(Canvas& canvas, const holdings::Snapshot& book, holdings::Part part, Clock::time_point now,
                   int left) {
    const Theme& theme = canvas.theme();
    const int height = (canvas.line() * 2) / 3;
    const int top = canvas.top() + ((canvas.line() - height) / 2);
    controls::label(canvas, holdings::name(part), true);
    std::optional<holdings::State> first;
    for (const holdings::Change& change : book.changes) {
      if (change.part == part && change.from != change.to) {
        first = change.from;
        break;
      }
    }
    const holdings::State began = first.value_or(book.rows.at(static_cast<std::size_t>(part)).state);
    fill(canvas.dc(), RECT{left, top, canvas.right(), top + height}, shade(theme, began));
    for (const holdings::Change& change : book.changes) {
      if (change.part != part || change.from == change.to) {
        continue;
      }
      const int from = place(change.at, now, left, canvas.right());
      fill(canvas.dc(), RECT{from, top, canvas.right(), top + height}, shade(theme, change.to));
    }
    canvas.advance(canvas.line());
  }

  // One figure of the process over the same axis: a column a sample, from the row's
  // lowest value in the window to its highest (so a step shows, whatever the level).
  // Those two are written small at the strip's left, the highest level with its top and
  // the lowest with its bottom - a scale where a scale is looked for, and a line less
  // than the words under it took (the user, 2026-12-02: "small y-axis labels instead of
  // range in line below, for compactness?").
  void figure(Canvas& canvas, std::string_view name, double Sample::*value, std::string_view unit,
              Clock::time_point now, int left) const {
    const Theme& theme = canvas.theme();
    HFONT small_font = canvas.smaller_font();
    HGDIOBJ page_font = SelectObject(canvas.dc(), small_font);
    TEXTMETRICW metrics{};
    GetTextMetricsW(canvas.dc(), &metrics);
    SelectObject(canvas.dc(), page_font);
    const int small_row = static_cast<int>(metrics.tmHeight);
    // (Tall enough for the two numbers, one over the other.)
    const int height = std::max(canvas.line() + (canvas.line() / 2), small_row * 2);
    const int top = canvas.top();
    double low = 0.0;
    double high = 0.0;
    if (!samples_.empty()) {
      const auto [least, most] = std::ranges::minmax_element(
          samples_, [value](const Sample& one, const Sample& other) { return one.*value < other.*value; });
      low = (*least).*value;
      high = (*most).*value;
    }
    const double latest = samples_.empty() ? 0.0 : samples_.back().*value;
    controls::label(canvas, std::format("{} {:.0f}{}", name, latest, unit), true);
    fill(canvas.dc(), RECT{left, top, canvas.right(), top + height}, theme.track);
    const double span = std::max(high - low, 1.0);
    const int column = std::max(1, (canvas.right() - left) / static_cast<int>(kSamples));
    for (const Sample& one : samples_) {
      const int right = place(one.at, now, left, canvas.right());
      if (right <= left) {
        continue;
      }
      // At least a pixel: a flat row is a line, not nothing.
      const int tall = 1 + static_cast<int>(((one.*value - low) / span) * static_cast<double>(height - 1));
      fill(canvas.dc(), RECT{std::max(left, right - column), top + height - tall, right, top + height},
           theme.accent);
    }
    const auto scale = [&canvas, left](double level, int at) {
      constexpr int kAir = 4;
      const std::wstring words = wide(std::format("{:.0f}", level));
      SIZE extent{};
      GetTextExtentPoint32W(canvas.dc(), words.c_str(), static_cast<int>(words.size()), &extent);
      TextOutW(canvas.dc(), left - kAir - static_cast<int>(extent.cx), at, words.c_str(),
               static_cast<int>(words.size()));
    };
    SelectObject(canvas.dc(), small_font);
    SetTextColor(canvas.dc(), theme.dim);
    scale(high, top);
    scale(low, top + height - small_row);
    SelectObject(canvas.dc(), page_font);
    DeleteObject(small_font);
    canvas.advance(height + (canvas.line() / 2));
  }

  void lanes(Canvas& canvas, const holdings::Snapshot& book, Clock::time_point now) const {
    canvas.heading(std::format("The last {} seconds (now at the right)", kWindow.count()));
    const int left = canvas.left() + (canvas.line() * controls::kLabelLines);
    for (std::size_t index = 0; index < holdings::kParts; ++index) {
      lane(canvas, book, static_cast<holdings::Part>(index), now, left);
    }
    legend(canvas, left);
    figure(canvas, "Processor", &Sample::processor_percent, " %", now, left);
    figure(canvas, "Memory", &Sample::private_mb, " MB", now, left);
    figure(canvas, "Handles", &Sample::handles, "", now, left);
    canvas.text("The process's figures (foobar2000 and every component), read while this page is open.", true);
  }

  static void legend(Canvas& canvas, int left) {
    constexpr std::array<holdings::State, 4> kShown{holdings::State::InUse, holdings::State::Kept,
                                                    holdings::State::SettingUp, holdings::State::None};
    constexpr std::array<std::wstring_view, 4> kWords{L"in use", L"kept", L"setting up, letting go", L"none"};
    const int box = canvas.line() / 2;
    int at = left;
    SetTextColor(canvas.dc(), canvas.theme().dim);
    for (std::size_t index = 0; index < kShown.size(); ++index) {
      const int middle = canvas.top() + (canvas.line() / 2);
      fill(canvas.dc(), RECT{at, middle - (box / 2), at + box, middle - (box / 2) + box},
           shade(canvas.theme(), kShown.at(index)));
      at += box + (canvas.line() / 3);
      const std::wstring_view words = kWords.at(index);
      RECT place{at, canvas.top(), canvas.right(), canvas.top() + canvas.line()};
      DrawTextW(canvas.dc(), words.data(), static_cast<int>(words.size()), &place, DT_SINGLELINE | DT_NOPREFIX);
      at += static_cast<int>(controls::text_size(canvas.dc(), words).cx) + canvas.line();
    }
    canvas.advance(canvas.line() + (canvas.line() / 2));
  }

  // The waits: a step down, the value, a step up; in use at once, and kept.
  void waits(Canvas& canvas) {
    canvas.heading("Waits (a change applies at once)");
    for (std::size_t index = 0; index < delays::kDelays; ++index) {
      const auto delay = static_cast<delays::Delay>(index);
      const delays::About& about = delays::about(delay);
      const milliseconds value = delays::get(delay);
      const std::array<RECT, 3> places = controls::stepper(canvas, about.name, delays::text(value), true);
      const auto step = [delay](int direction) {
        settings::save_delay(delay, delays::stepped(delay, delays::get(delay), direction));
        PictureKeeper::instance().delays_changed();
        SessionKeeper::instance().delays_changed();
      };
      hits_.push_back(Hit{.place = places[0], .step = [step] { step(-1); }});
      hits_.push_back(Hit{.place = places[2], .step = [step] { step(1); }});
      controls::note(canvas, std::format("{}{}", about.words, value == about.usual ? "" : " (not the usual value)"));
    }
  }

  static void changes(Canvas& canvas, const holdings::Snapshot& book, Clock::time_point now) {
    canvas.heading("Changes, newest first");
    if (book.changes.empty()) {
      canvas.text("none yet: nothing has been cast since foobar2000 started", true);
      return;
    }
    const std::size_t shown = std::min(book.changes.size(), kChangesShown);
    for (std::size_t back = 0; back < shown; ++back) {
      const holdings::Change& change = book.changes.at(book.changes.size() - 1 - back);
      canvas.text(std::format("{} ago  {}", ago(change.at, now), holdings::text(change)),
                  change.from == change.to);
    }
  }

  std::vector<Hit> hits_;
  std::deque<Sample> samples_;
  std::uint64_t last_ticks_ = 0;
};

class ResourcesPage : public preferences_page_v3 {
 public:
  const char* get_name() override { return "Resources"; }
  GUID get_guid() override { return pages::kResourcesPage; }
  GUID get_parent_guid() override { return pages::kDebugBranch; }
  preferences_page_instance::ptr instantiate(fb2k::hwnd_t parent,
                                             preferences_page_callback::ptr callback) override {
    return fb2k::service_new<LivePageInstance>(parent, std::make_shared<ResourcesContent>(), std::move(callback));
  }
};

preferences_page_factory_t<ResourcesPage> g_resources_page;
// (After the pages of settings: what is under Debug is for finding out.)
constexpr double kDebugLast = 100.0;
preferences_branch_factory g_debug_branch(pages::kDebugBranch, pages::kChromecastPage, "Debug", kDebugLast);

}  // namespace
}  // namespace foc
