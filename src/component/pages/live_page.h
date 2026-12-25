// A preferences page that paints everything itself (see charts.h) once a second, and
// scrolls when what it shows is taller than the space the preferences dialog gives it.
// A page of settings also answers clicks and the mouse wheel, and keeps its edits until
// Apply. The page only exists while it is open.
//
// A scroll moves what is on the screen already and paints only the strip it uncovers (the
// page's drawing steps over the rest: charts.h); a painting asks the heap for nothing.
#pragma once

#include <SDK/foobar2000.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>

namespace foc {

// What a page shows and, for a page of settings, how it answers.
class PageContent {
 public:
  PageContent() = default;
  virtual ~PageContent() = default;
  PageContent(const PageContent&) = delete;
  PageContent& operator=(const PageContent&) = delete;
  PageContent(PageContent&&) = delete;
  PageContent& operator=(PageContent&&) = delete;

  // Paints the page's content into `dc`. `area` is the visible width and height, with its
  // top moved up by how far the page is scrolled: drawing starts at area.top as usual, and
  // what falls outside the window is simply not seen (nor drawn: what is not in the clip
  // box is stepped over). Returns how tall the content is, in pixels, from area.top.
  virtual int draw(HDC dc, const RECT& area) = 0;
  // A count that changes whenever what the page would paint does, for a page that can tell
  // when what it shows has changed: it is then
  // painted on a change and not every second (a page left open on figures that stand
  // still - nothing playing - painted them anew sixty times a minute). None: it may
  // change at any time (a count of seconds on it, say), and is painted every second.
  [[nodiscard]] virtual std::optional<std::uint64_t> version() { return std::nullopt; }
  // Finer still: the rows - from and to, in pixels down the content as last drawn - that
  // would look otherwise if the page were drawn now. Only those are painted again; none
  // at all if nothing changed. Asked once a second (the page's tick: the moment to read
  // what it shows, too). Nothing: it cannot say (`version`, else every second, decides).
  // The rows are the page's own (kept by it until the next call).
  struct Rows {
    int top = 0;
    int bottom = 0;
  };
  [[nodiscard]] virtual std::optional<std::span<const Rows>> changed_rows() { return std::nullopt; }
  // How often the page's tick comes, in ms (asked after each): a page with a row that moves
  // faster than once a second may ask for more, while it shows one.
  [[nodiscard]] virtual unsigned refresh_ms() { return kTickMs; }
  static constexpr unsigned kTickMs = 1000;
  // A click at `where` (the window's coordinates). True if the page changed.
  virtual bool click(POINT /*where*/) { return false; }
  // A right click at `where` (the window's coordinates): the page's menu there, if any. True if
  // the page changed.
  virtual bool context(POINT /*where*/) { return false; }
  // A double click at `where`: true if the page's edits are to be applied at once (a
  // visualizer's name: cast it). Otherwise it is a click like any other.
  virtual bool double_click(POINT /*where*/) { return false; }
  // The wheel turned over the value at `where` once the pointer settled there (`steps`, positive away
  // from the user: core/pages/value_input.h). True if it changed the value.
  virtual bool wheel(POINT /*where*/, int /*steps*/) { return false; }
  // The value under `where` the wheel may step, once the pointer has settled on it: its place.
  // Nothing: the wheel scrolls the page there.
  [[nodiscard]] virtual std::optional<RECT> wheel_place(POINT /*where*/) { return std::nullopt; }
  // The value now shown taking the wheel: the one at `where` (the pointer settled there), or none.
  // The places to paint again (the page's own, kept until the next call).
  [[nodiscard]] virtual std::span<const RECT> wheel_ready(std::optional<POINT> /*where*/) { return {}; }
  // A press at `where` that steps again while held (a value's step button): its place. Nothing if
  // a press there does not repeat.
  [[nodiscard]] virtual std::optional<RECT> repeats(POINT /*where*/) { return std::nullopt; }
  // Something under `where` answers a click (the pointer becomes a hand).
  virtual bool over_control(POINT /*where*/) { return false; }
  // The pointer is over `where` now (nothing: it left the page). The places to paint again, in the
  // window's coordinates (the page's own, kept until the next call): none if what it shows is the same.
  [[nodiscard]] virtual std::span<const RECT> hover(std::optional<POINT> /*where*/) { return {}; }
  // For the preferences dialog (preferences_state flags), and its buttons.
  virtual t_uint32 state() { return preferences_state::dark_mode_supported; }
  virtual void apply() {}
  virtual void restore_defaults() {}
};

class LivePageInstance : public preferences_page_instance {
 public:
  // The dialog is told through `callback` when an edit changes whether there is something
  // to apply (a page that only shows has none). `name`: the page's (a literal - kept), for
  // what its painting cost, told when it closes.
  LivePageInstance(HWND parent, std::shared_ptr<PageContent> content, preferences_page_callback::ptr callback,
                   const char* name);
  ~LivePageInstance();
  LivePageInstance(const LivePageInstance&) = delete;
  LivePageInstance& operator=(const LivePageInstance&) = delete;
  LivePageInstance(LivePageInstance&&) = delete;
  LivePageInstance& operator=(LivePageInstance&&) = delete;

  t_uint32 get_state() override { return content_->state(); }
  fb2k::hwnd_t get_wnd() override { return window_; }
  void apply() override;
  void reset() override;

 private:
  void create(HWND parent, const char* name);

  std::shared_ptr<PageContent> content_;
  preferences_page_callback::ptr callback_;
  HWND window_ = nullptr;
};

}  // namespace foc
