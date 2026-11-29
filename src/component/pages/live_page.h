// A preferences page that paints everything itself (see charts.h) once a second, and
// scrolls when what it shows is taller than the space the preferences dialog gives it.
// A page of settings also answers clicks and the mouse wheel, and keeps its edits until
// Apply. The page only exists while it is open.
#pragma once

#include <SDK/foobar2000.h>

#include <memory>

namespace foc {

// Paints a page's content into `dc`. `area` is the visible width and height, with its
// top moved up by how far the page is scrolled: drawing starts at area.top as usual,
// and what falls outside the window is simply not seen. Returns how tall the content
// is, in pixels, from area.top.
using DrawPage = int (*)(HDC dc, const RECT& area);

// What a page shows and, for a page of settings, how it answers.
class PageContent {
 public:
  PageContent() = default;
  virtual ~PageContent() = default;
  PageContent(const PageContent&) = delete;
  PageContent& operator=(const PageContent&) = delete;
  PageContent(PageContent&&) = delete;
  PageContent& operator=(PageContent&&) = delete;

  // As DrawPage.
  virtual int draw(HDC dc, const RECT& area) = 0;
  // A click at `where` (the window's coordinates). True if the page changed.
  virtual bool click(POINT /*where*/) { return false; }
  // The wheel turned over `where` (notches, positive away from the user). True if it
  // changed a value; otherwise the page scrolls.
  virtual bool wheel(POINT /*where*/, int /*notches*/) { return false; }
  // Something under `where` answers a click (the pointer becomes a hand).
  virtual bool over_control(POINT /*where*/) { return false; }
  // For the preferences dialog (preferences_state flags), and its buttons.
  virtual t_uint32 state() { return preferences_state::dark_mode_supported; }
  virtual void apply() {}
  virtual void restore_defaults() {}
};

class LivePageInstance : public preferences_page_instance {
 public:
  // A page that only shows.
  LivePageInstance(HWND parent, DrawPage draw);
  // A page of settings: the dialog is told through `callback` when an edit changes
  // whether there is something to apply.
  LivePageInstance(HWND parent, std::shared_ptr<PageContent> content,
                   preferences_page_callback::ptr callback);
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
  void create(HWND parent);

  std::shared_ptr<PageContent> content_;
  preferences_page_callback::ptr callback_;
  HWND window_ = nullptr;
};

}  // namespace foc
