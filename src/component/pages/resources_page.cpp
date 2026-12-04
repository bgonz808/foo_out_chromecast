// Preferences > Output > Chromecast > Debug > Resources: what of ours exists right now,
// part by part and why; the last minute as lanes over one time axis - each part's state,
// and under them, on the same axis, what the process took (so that a step in memory
// stands under the change that made it); the waits that decide when a part is let go,
// to change while it runs; and every change as it happened.
//
// The record is core/diagnostics/holdings.h and is kept whether or not the page is open
// (it costs nothing: parts write to it when they change). The process's figures, and
// ours in it, are read here, once a second, only while the page is open: their rows
// begin when it opens. Only rows whose words changed are painted again.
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
#include "core/diagnostics/moved_bytes.h"
#include "core/diagnostics/own_heap.h"
#include "core/diagnostics/own_threads.h"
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

// What the process, and we in it, took in a second (read while the page is open).
struct Sample {
  Clock::time_point at;
  double processor_percent = 0.0;  // the whole process, of one processor
  double ours_percent = 0.0;       // our threads (own_threads.h), of one processor
  double private_mb = 0.0;         // the whole process
  double handles = 0.0;
  double heap_mb = 0.0;            // what our code holds on the heap (own_heap.h)
  double heap_blocks = 0.0;
  double allocations = 0.0;        // our code's allocations in that second
  double requested_mb = 0.0;       // and the room they asked for (own_heap.h: requested)
  double moved_mb = 0.0;           // what our code's copies wrote in that second (moved_bytes.h)
  double page_faults = 0.0;        // the whole process's page faults in that second (all kinds)
  std::array<double, moved::kStages> moved_by_stage{};  // the same, stage by stage (MB)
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

// How long, by its size: seconds under a minute, minutes under an hour, then hours - so
// that the words, and the row they are in, change once a second only while it is
// seconds, once a minute after (the user, 2026-12-02: "orders of magnitude fewer [redraws]
// when age matches the magnitude"). The exact milliseconds of a change are in its own
// words ("after 237 ms").
std::string ago(Clock::time_point then, Clock::time_point now) {
  constexpr std::int64_t kSecondsPerMinute = 60;
  constexpr std::int64_t kSecondsPerHour = 3600;
  const std::int64_t elapsed = std::max<std::int64_t>(std::chrono::duration_cast<seconds>(now - then).count(), 0);
  if (elapsed < kSecondsPerMinute) {
    return std::format("{} s", elapsed);
  }
  if (elapsed < kSecondsPerHour) {
    return std::format("{} min", elapsed / kSecondsPerMinute);
  }
  return std::format("{} h", elapsed / kSecondsPerHour);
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

// The page as rows: each with what it shows (equal words: equal pixels) and where it was
// last drawn. Drawn from these, and once a second built again and set against them: only
// the rows whose words changed are painted again (the user, 2026-12-02: "Nothing
// happening means no work, no change means no work, granular as needed").
enum class Kind : std::uint8_t { Signals, Part, Moving, Waits, Heading, Change };
struct Row {
  Kind kind = Kind::Signals;
  std::size_t index = 0;  // which part, which change
  std::string shown;      // what it shows, in words
  int top = 0;            // where it was drawn, down the content, in pixels
  int bottom = 0;
};

class ResourcesContent : public PageContent {
 public:
  int draw(HDC dc, const RECT& area) override {
    const Theme theme = current_theme();
    const Clock::time_point now = Clock::now();
    if (samples_.empty()) {
      sample(now);
    }
    // The rows the tick just built, when this painting follows it (the tick found rows
    // changed and asked for them): built once a second, not twice. Otherwise built now.
    // Either way fresh_ is left holding the rows as last painted (before).
    constexpr milliseconds kSameTick{250};
    if (fresh_at_ && now - *fresh_at_ < kSameTick && fresh_.size() == rows_.size()) {
      rows_.swap(fresh_);
    } else {
      fresh_.swap(rows_);
      model(now, rows_);
    }
    fresh_at_.reset();
    std::vector<Row>& before = fresh_;
    RECT clip{};
    GetClipBox(dc, &clip);
    fill(dc, clip, theme.background);
    HGDIOBJ old_font = SelectObject(dc, theme.font);
    Canvas canvas(dc, area, theme);
    hits_.clear();
    const auto mark = [&canvas, &area](Row& row, int top) {
      row.top = top - static_cast<int>(area.top);
      row.bottom = canvas.top() - static_cast<int>(area.top);
    };
    for (std::size_t at = 0; at < rows_.size(); ++at) {
      Row& row = rows_[at];
      const int top = canvas.top();
      draw_row(canvas, row, now, clip);
      mark(row, top);
      // A row outside what is painted keeps the words it was painted with: what changed
      // in it since is found at the next tick.
      const bool painted = row.bottom + static_cast<int>(area.top) > clip.top &&
                           row.top + static_cast<int>(area.top) < clip.bottom;
      if (!painted && before.size() == rows_.size()) {
        row.shown.swap(before[at].shown);  // (before is built again at the next tick)
      }
    }
    SelectObject(dc, old_font);
    return canvas.height(area);
  }

  // Once a second: the process read, and the rows that would look otherwise now.
  [[nodiscard]] std::optional<std::vector<Rows>> changed_rows() override {
    const Clock::time_point now = Clock::now();
    sample(now);
    model(now, fresh_);
    fresh_at_ = now;  // (kept for the painting this asks for)
    if (fresh_.size() != rows_.size()) {
      return std::nullopt;  // rows came or went: all of it
    }
    std::vector<Rows> changed;
    for (std::size_t at = 0; at < fresh_.size(); ++at) {
      if (fresh_[at].shown != rows_[at].shown) {
        changed.push_back(Rows{.top = rows_[at].top, .bottom = rows_[at].bottom});
      }
    }
    return changed;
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

  // The record, taken again only when it has changed (holdings::version): it is 240
  // changes with their words, and was copied whole at every painting until 0.0.75.
  const holdings::Snapshot& book() FOC_LIFETIMEBOUND {
    if (const std::uint64_t now = holdings::version(); !book_version_ || *book_version_ != now) {
      book_ = holdings::snapshot();
      book_version_ = now;
    }
    return book_;
  }

  // Once a second at most.
  void sample(Clock::time_point now) {
    constexpr milliseconds kEvery{900};
    constexpr double kTicksPerSecond = 1e7;
    constexpr double kPercent = 100.0;
    if (!samples_.empty() && now - samples_.back().at < kEvery) {
      return;
    }
    Sample next{.at = now};
    const std::uint64_t spent = processor_ticks();
    const own_threads::Figures threads = own_threads::figures();
    const own_heap::Figures heap = own_heap::figures();
    const double took =
        samples_.empty() ? 0.0 : std::chrono::duration<double>(now - samples_.back().at).count();
    if (took > 0.0) {  // (none before the first sample)
      const auto percent = [took](std::uint64_t from, std::uint64_t to) {
        return to >= from ? (static_cast<double>(to - from) / kTicksPerSecond / took) * kPercent : 0.0;
      };
      next.processor_percent = percent(last_ticks_, spent);
      next.ours_percent = std::min(percent(last_ours_, threads.ticks), next.processor_percent);
      next.allocations = static_cast<double>(heap.allocations - last_allocations_) / took;
      next.requested_mb = static_cast<double>(heap.requested - last_requested_) / kMegabyte / took;
      const std::array<std::uint64_t, moved::kStages> moved_now = moved::totals();
      for (std::size_t stage = 0; stage < moved::kStages; ++stage) {
        next.moved_by_stage.at(stage) =
            static_cast<double>(moved_now.at(stage) - last_moved_.at(stage)) / kMegabyte / took;
        next.moved_mb += next.moved_by_stage.at(stage);
      }
    }
    last_requested_ = heap.requested;
    last_moved_ = moved::totals();
    last_ticks_ = spent;
    last_ours_ = threads.ticks;
    last_allocations_ = heap.allocations;
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the extended form of the same structure
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
                             sizeof(memory)) != 0) {
      next.private_mb = static_cast<double>(memory.PrivateUsage) / kMegabyte;
      if (took > 0.0 && memory.PageFaultCount >= last_faults_) {
        next.page_faults = static_cast<double>(memory.PageFaultCount - last_faults_) / took;
      }
      last_faults_ = memory.PageFaultCount;
    }
    DWORD handles = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handles);
    next.handles = static_cast<double>(handles);
    next.heap_mb = static_cast<double>(heap.bytes) / kMegabyte;
    next.heap_blocks = static_cast<double>(heap.blocks);
    samples_.push_back(next);
    if (samples_.size() > kSamples) {
      samples_.pop_front();
    }
  }

  // What the page would show now, row by row, into `rows` (a list kept: its memory reused).
  void model(Clock::time_point now, std::vector<Row>& rows) {
    const holdings::Snapshot& record = book();
    rows.clear();
    rows.push_back(Row{.kind = Kind::Signals, .index = 0, .shown = signals_text() + "\n" + resources::text()});
    for (std::size_t index = 0; index < holdings::kParts; ++index) {
      const PartText text = part_text(record.rows.at(index), now);
      rows.push_back(Row{.kind = Kind::Part, .index = index, .shown = text.state + "|" + text.age + "|" + text.why});
    }
    // The lanes and the process's figures move with the clock: a new sample, or a change
    // inside the window, and they are another picture.
    std::string moving = samples_.empty() ? std::string() : std::to_string(samples_.back().at.time_since_epoch().count());
    for (const holdings::Change& change : record.changes) {
      if (now - change.at < kWindow) {
        moving += "|" + std::to_string(std::chrono::duration_cast<seconds>(now - change.at).count());
      }
    }
    for (const holdings::Row& row : record.rows) {
      moving += std::string(holdings::name(row.state));
    }
    rows.push_back(Row{.kind = Kind::Moving, .index = 0, .shown = std::move(moving)});
    std::string waits;
    for (std::size_t index = 0; index < delays::kDelays; ++index) {
      waits += std::to_string(delays::get(static_cast<delays::Delay>(index)).count()) + "|";
    }
    rows.push_back(Row{.kind = Kind::Waits, .index = 0, .shown = std::move(waits)});
    rows.push_back(Row{.kind = Kind::Heading, .index = 0, .shown = record.changes.empty() ? "none" : "some"});
    const std::size_t shown = std::min(record.changes.size(), kChangesShown);
    for (std::size_t back = 0; back < shown; ++back) {
      const std::size_t at = record.changes.size() - 1 - back;
      const holdings::Change& change = record.changes.at(at);
      rows.push_back(Row{.kind = Kind::Change,
                         .index = at,
                         .shown = std::format("{} ago  {}", ago(change.at, now), holdings::text(change))});
    }
  }

  // A row is drawn only if any of it is to be painted (`clip`, in the drawing's own
  // pixels): it still takes its place, so that what follows is where it was.
  void draw_row(Canvas& canvas, const Row& row, Clock::time_point now, const RECT& clip) {
    const holdings::Snapshot& record = book_;
    switch (row.kind) {
      case Kind::Signals:
        signals(canvas);
        break;
      case Kind::Part:
        if (row.index == 0) {
          canvas.heading("Parts");
          columns(canvas);
        }
        part(canvas, record.rows.at(row.index), row.index, now);
        break;
      case Kind::Moving:
        lanes(canvas, record, now);
        break;
      case Kind::Waits:
        waits(canvas);
        break;
      case Kind::Heading:
        canvas.heading("Changes, newest first");
        if (record.changes.empty()) {
          canvas.text("none yet: nothing has been cast since foobar2000 started", true);
        }
        break;
      case Kind::Change: {
        const holdings::Change& change = record.changes.at(row.index);
        const bool seen = canvas.top() < clip.bottom && canvas.top() + canvas.line() > clip.top;
        if (seen) {
          canvas.text(row.shown, change.from == change.to);
        } else {
          canvas.advance(canvas.line() + (canvas.line() / 4));  // (as canvas.text advances)
        }
        break;
      }
    }
  }

  static std::string signals_text() {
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
    return std::format("Output: {}   Playback: {}   Picture: {}", ours ? "Chromecast" : "another", playing, picture);
  }

  static void signals(Canvas& canvas) {
    canvas.text(signals_text());
    canvas.text(std::format("Objects of ours held now: {}", resources::text()), true);
  }

  struct PartText {
    std::string state;
    std::string age;
    std::string why;
  };
  static PartText part_text(const holdings::Row& row, Clock::time_point now) {
    std::string why = row.why;
    if (row.until) {
      if (!why.empty()) {
        why += "; ";
      }
      why += *row.until > now ? std::format("let go in {}", ago(now, *row.until)) : std::string("let go now");
    }
    const bool never = row.since == Clock::time_point{};
    return PartText{.state = std::string(holdings::name(row.state)),
                    .age = never ? std::string("-") : ago(row.since, now),
                    .why = std::move(why)};
  }

  // The parts' columns, as wide as what they hold (the user, 2026-12-02: "cols are not
  // sized reasonably here?"): the state as wide as its longest word, how long as wide as
  // "59 min", and the reason the rest.
  void columns(const Canvas& canvas) {
    const int gap = canvas.line();
    int state = 0;
    for (const holdings::State each : {holdings::State::None, holdings::State::SettingUp, holdings::State::InUse,
                                       holdings::State::Kept, holdings::State::LettingGo}) {
      state = std::max(state, static_cast<int>(controls::text_size(canvas.dc(), wide(holdings::name(each))).cx));
    }
    // (The widest it can be, not the widest now: a row whose age changes must not move the
    // others' columns - only that row is painted again.)
    int age = 0;
    for (const std::wstring_view widest : {L"59 s", L"59 min", L"23 h"}) {
      age = std::max(age, static_cast<int>(controls::text_size(canvas.dc(), widest).cx));
    }
    state_left_ = canvas.left() + (canvas.line() * controls::kLabelLines);
    age_left_ = state_left_ + state + gap;
    why_left_ = age_left_ + age + gap;
  }

  void part(Canvas& canvas, const holdings::Row& row, std::size_t index, Clock::time_point now) const {
    const PartText text = part_text(row, now);
    const bool none = row.state == holdings::State::None;
    controls::label(canvas, holdings::name(static_cast<holdings::Part>(index)), !none);
    cell(canvas, text.state, state_left_, age_left_, none);
    cell(canvas, text.age, age_left_, why_left_, true);
    cell(canvas, text.why, why_left_, canvas.right(), true);
    canvas.advance(canvas.line());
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

  // One figure over the same axis: a column a sample. `whole` from its lowest in the
  // window to its highest (so a step shows, whatever the level), or from nought; with
  // `ours`, the part of each column that is ours drawn solid and the rest faint, on the
  // same scale from nought. The scale's two ends are written small at the strip's left.
  void figure(Canvas& canvas, std::string_view label, double Sample::*whole, double Sample::*ours, bool from_nought,
              Clock::time_point now, int left) const {
    const Theme& theme = canvas.theme();
    HFONT small_font = canvas.smaller_font();
    HGDIOBJ page_font = SelectObject(canvas.dc(), small_font);
    TEXTMETRICW metrics{};
    GetTextMetricsW(canvas.dc(), &metrics);
    SelectObject(canvas.dc(), page_font);
    const int small_row = static_cast<int>(metrics.tmHeight);
    const int height = std::max(canvas.line() + (canvas.line() / 2), small_row * 2);
    const int top = canvas.top();
    double low = 0.0;
    double high = 0.0;
    if (!samples_.empty()) {
      const auto [least, most] = std::ranges::minmax_element(
          samples_, [whole](const Sample& one, const Sample& other) { return one.*whole < other.*whole; });
      low = from_nought || ours != nullptr ? 0.0 : (*least).*whole;
      high = (*most).*whole;
    }
    controls::label(canvas, label, true);
    fill(canvas.dc(), RECT{left, top, canvas.right(), top + height}, theme.track);
    const double span = std::max(high - low, 1.0);
    const int column = std::max(1, (canvas.right() - left) / static_cast<int>(kSamples));
    constexpr int kFaintShare = 38;
    const COLORREF faint = blend(theme.accent, theme.background, kFaintShare);
    const auto tall_of = [&](double value) {
      return 1 + static_cast<int>(((std::max(value, low) - low) / span) * static_cast<double>(height - 1));
    };
    for (const Sample& one : samples_) {
      const int right = place(one.at, now, left, canvas.right());
      if (right <= left) {
        continue;
      }
      const RECT bar{std::max(left, right - column), 0, right, 0};
      const int tall = tall_of(one.*whole);
      const int solid = ours != nullptr ? std::min(tall_of(one.*ours), tall) : tall;
      fill(canvas.dc(), RECT{bar.left, top + height - tall, bar.right, top + height - solid},
           ours != nullptr ? faint : theme.accent);
      fill(canvas.dc(), RECT{bar.left, top + height - solid, bar.right, top + height}, theme.accent);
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

  void lanes(Canvas& canvas, const holdings::Snapshot& record, Clock::time_point now) const {
    canvas.heading(std::format("The last {} seconds (now at the right)", kWindow.count()));
    const int left = canvas.left() + (canvas.line() * controls::kLabelLines);
    for (std::size_t index = 0; index < holdings::kParts; ++index) {
      lane(canvas, record, static_cast<holdings::Part>(index), now, left);
    }
    legend(canvas, left);
    const Sample latest = samples_.empty() ? Sample{} : samples_.back();
    figure(canvas, std::format("Processor {:.0f} %, ours {:.0f} %", latest.processor_percent, latest.ours_percent),
           &Sample::processor_percent, &Sample::ours_percent, true, now, left);
    figure(canvas, std::format("Memory {:.0f} MB", latest.private_mb), &Sample::private_mb, nullptr, false, now,
           left);
    figure(canvas, std::format("Ours, heap {:.1f} MB", latest.heap_mb), &Sample::heap_mb, nullptr, false, now,
           left);
    figure(
        canvas,
        std::format("Our allocations {:.0f}/s, {:.1f} MB/s asked", latest.allocations, latest.requested_mb),
        &Sample::allocations, nullptr, true, now, left);
    figure(canvas, std::format("Our copies {:.1f} MB/s written", latest.moved_mb), &Sample::moved_mb, nullptr,
           true, now, left);
    figure(canvas, std::format("Page faults {:.0f}/s", latest.page_faults), &Sample::page_faults, nullptr,
           true, now, left);
    figure(canvas, std::format("Handles {:.0f}", latest.handles), &Sample::handles, nullptr, false, now, left);
    canvas.text(std::format("Processor: % of one processor (Task Manager and Process Explorer: of all {}); solid: "
                            "our threads.",
                            processors_),
                true);
    canvas.text(std::format("Memory and handles: the whole process. Ours: what our code holds on the heap ({:.0f} "
                            "blocks), not what drivers set aside for us.",
                            latest.heap_blocks),
                true);
    constexpr double kShownMb = 0.05;
    std::string stages;
    for (std::size_t stage = 0; stage < moved::kStages; ++stage) {
      if (latest.moved_by_stage.at(stage) >= kShownMb) {
        stages += std::format("{}{} {:.1f}", stages.empty() ? "" : ", ",
                              moved::name(static_cast<moved::Stage>(stage)), latest.moved_by_stage.at(stage));
      }
    }
    canvas.text("Our copies by stage, MB/s written: " + (stages.empty() ? std::string("none") : stages) + ".",
                true);
    canvas.text(
        "Each its own kind, never added together: allocations' MB is room asked for (often a free block "
        "used again: nothing touched); copies are bytes our code writes; page faults are the whole "
        "process's, of every kind (a first touch: 4 KB zeroed by Windows). What the memory bus carries is "
        "not measured.",
        true);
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

  std::vector<Hit> hits_;
  std::vector<Row> rows_;   // as painted
  std::vector<Row> fresh_;  // as the last tick built them; after a painting, as painted before it
  std::optional<Clock::time_point> fresh_at_;
  std::deque<Sample> samples_;
  holdings::Snapshot book_;
  std::optional<std::uint64_t> book_version_;
  std::uint64_t last_ticks_ = 0;
  std::uint64_t last_ours_ = 0;
  std::uint64_t last_allocations_ = 0;
  std::uint64_t last_requested_ = 0;
  DWORD last_faults_ = 0;
  std::array<std::uint64_t, moved::kStages> last_moved_{};
  DWORD processors_ = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
  int state_left_ = 0;
  int age_left_ = 0;
  int why_left_ = 0;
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
