#include "live_page.h"

#include <Uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include "../video/video_board.h"
#include "core/pages/value_input.h"

namespace foc {
namespace {

constexpr const wchar_t* kWindowClass = L"foo_out_chromecast.live_page";
constexpr UINT_PTR kRefreshTimer = 1;
constexpr UINT_PTR kHoldTimer = 2;    // a step button held down: its repeats
constexpr UINT_PTR kSettleTimer = 3;  // the pointer resting on a value: when it takes the wheel
constexpr UINT kRefreshMs = PageContent::kTickMs;
// One notch of the mouse wheel, or one click on a scroll arrow, moves this share of
// the visible height.
constexpr int kStepsPerPage = 8;
constexpr int kWheelNotch = WHEEL_DELTA;

// The off-screen picture a page paints through: kept while the page is open and its size
// stays. (Made anew for every paint, its memory was first touched every time: ~300 page
// faults a second with the Resources page open - the page that counts them - measured
// 2026-12-06.)
class BackBuffer {
 public:
  BackBuffer() = default;
  BackBuffer(const BackBuffer&) = delete;
  BackBuffer& operator=(const BackBuffer&) = delete;
  BackBuffer(BackBuffer&&) = delete;
  BackBuffer& operator=(BackBuffer&&) = delete;
  ~BackBuffer() { let_go(); }

  // A memory DC holding a picture of this size, made only when the size changed; null if
  // none could be made.
  [[nodiscard]] HDC fit(HDC screen, int width, int height) {
    if (memory_ != nullptr && width == width_ && height == height_) {
      return memory_;
    }
    let_go();
    memory_ = CreateCompatibleDC(screen);
    bitmap_ = CreateCompatibleBitmap(screen, width, height);
    if (memory_ == nullptr || bitmap_ == nullptr) {
      let_go();
      return nullptr;
    }
    previous_ = SelectObject(memory_, bitmap_);
    width_ = width;
    height_ = height;
    return memory_;
  }

 private:
  void let_go() noexcept {
    if (memory_ != nullptr) {
      if (previous_ != nullptr) {
        SelectObject(memory_, previous_);
      }
      DeleteDC(memory_);
    }
    if (bitmap_ != nullptr) {
      DeleteObject(bitmap_);
    }
    memory_ = nullptr;
    bitmap_ = nullptr;
    previous_ = nullptr;
    width_ = 0;
    height_ = 0;
  }

  HDC memory_ = nullptr;
  HBITMAP bitmap_ = nullptr;
  HGDIOBJ previous_ = nullptr;
  int width_ = 0;
  int height_ = 0;
};

// What painting the page cost the UI thread while it was open (its thread's own cycles, and
// the time), told once when it closes: a page must never make foobar2000's UI sluggish.
class PaintCost {
 public:
  // Around one paint.
  void began() noexcept {
    QueryThreadCycleTime(GetCurrentThread(), &began_cycles_);
    began_ = std::chrono::steady_clock::now();
  }
  void ended() noexcept {
    ULONG64 cycles = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles);
    const auto micros = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - began_)
            .count());
    const std::uint64_t spent = cycles - began_cycles_;
    ++paints_;
    micros_ += micros;
    cycles_ += spent;
    longest_micros_ = std::max(longest_micros_, micros);
    longest_cycles_ = std::max(longest_cycles_, spent);
  }

  // Once, as the page closes (the one string made: here, not in a paint).
  void tell(const char* name) const {
    if (paints_ == 0) {
      return;
    }
    constexpr double kMillion = 1e6;
    constexpr double kThousand = 1e3;
    const auto open_s =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - opened_);
    const auto count = static_cast<double>(paints_);
    VideoBoard::instance().add_event(std::format(
        "Page {}: {} paints in {} s, {:.2f} ms and {:.2f} M cycles each, the longest {:.2f} ms and {:.2f} M "
        "cycles",
        name, paints_, open_s.count(), static_cast<double>(micros_) / count / kThousand,
        static_cast<double>(cycles_) / count / kMillion, static_cast<double>(longest_micros_) / kThousand,
        static_cast<double>(longest_cycles_) / kMillion));
  }

 private:
  std::chrono::steady_clock::time_point opened_ = std::chrono::steady_clock::now();
  std::chrono::steady_clock::time_point began_;
  ULONG64 began_cycles_ = 0;
  std::uint64_t paints_ = 0;
  std::uint64_t micros_ = 0;
  std::uint64_t cycles_ = 0;
  std::uint64_t longest_micros_ = 0;
  std::uint64_t longest_cycles_ = 0;
};

struct PageState {
  std::shared_ptr<PageContent> page;
  preferences_page_callback::ptr callback;  // empty for a page that only shows
  int scroll = 0;                           // how far the content is scrolled, in pixels
  int content = 0;                          // how tall the content was when last painted
  std::optional<std::uint64_t> painted;     // the page's version when last painted, if it has one
  BackBuffer back;                          // what paints go through
  PaintCost cost;                           // what its paints cost the UI thread
  UINT tick_ms = kRefreshMs;                // its tick's interval now (refresh_ms)
  const char* name = "";                    // the page's (a literal)
  bool hovering = false;                    // told when the pointer leaves (TrackMouseEvent)
  std::optional<POINT> at;                  // where the pointer was last told to be (WM_MOUSEMOVE)
  pages::WheelSettle settle;                // whether the wheel is a value's (core/pages/value_input.h)
  // A step button held down: where it was pressed, its place, since when.
  struct Held {
    POINT where{};
    RECT place{};
    std::uint64_t since = 0;
  };
  std::optional<Held> held;
};

// An edit: paint again, and tell the dialog (its Apply button follows).
void edited(HWND window, const PageState& state) {
  InvalidateRect(window, nullptr, FALSE);
  if (state.callback.is_valid()) {
    state.callback->on_state_changed();
  }
}

PageState* state_of(HWND window) {
  // The window's own slot.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr)
  return reinterpret_cast<PageState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
}

// The value shown taking the wheel: the one under `where` once the pointer has settled there; else
// none.
void show_ready(HWND window, const PageState& state, std::optional<POINT> where) {
  if (where.has_value() &&
      (!state.settle.settled(GetTickCount64()) || !state.page->wheel_place(*where).has_value())) {
    where.reset();
  }
  for (const RECT& place : state.page->wheel_ready(where)) {
    InvalidateRect(window, &place, FALSE);
  }
}

int visible_height(HWND window) {
  RECT client{};
  GetClientRect(window, &client);
  return static_cast<int>(client.bottom);
}

// Tells the scroll bar how tall the content is and where it is scrolled to. The bar
// disappears by itself when everything fits.
void update_scroll_bar(HWND window, const PageState& state) {
  SCROLLINFO info{};
  info.cbSize = sizeof(info);
  info.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
  info.nMin = 0;
  info.nMax = std::max(state.content - 1, 0);
  info.nPage = static_cast<UINT>(std::max(visible_height(window), 0));
  info.nPos = state.scroll;
  SetScrollInfo(window, SB_VERT, &info, TRUE);
}

// Moves to `scroll`, kept within the content: what is on the screen is moved (by Windows,
// a copy within the window) and only the strip that uncovers is painted - a step of the
// wheel paints an eighth of the page, not all of it. Painted at once: left to WM_PAINT,
// which comes after every other message, a busy UI thread took several steps first, each
// moving the strip not painted yet down with the rest - the page showed the same heading
// stacked down the window until the paint came (the user's screenshot, 2026-12-06).
void scroll_to(HWND window, PageState& state, int scroll) {
  const int most = std::max(state.content - visible_height(window), 0);
  const int wanted = std::clamp(scroll, 0, most);
  if (wanted != state.scroll) {
    const int by = state.scroll - wanted;
    state.scroll = wanted;
    update_scroll_bar(window, state);
    ScrollWindowEx(window, 0, by, nullptr, nullptr, nullptr, nullptr, SW_INVALIDATE);
    UpdateWindow(window);
  }
}

// The page's tick, once a second: what may have changed is painted again. A page that
// names its changed rows has those painted and nothing else; one with a version, all of
// it when that has moved; any other, all of it.
void on_tick(HWND window, const PageState* state) {
  if (state == nullptr) {
    InvalidateRect(window, nullptr, FALSE);
    return;
  }
  if (const std::optional<std::span<const PageContent::Rows>> rows = state->page->changed_rows(); rows) {
    RECT client{};
    GetClientRect(window, &client);
    for (const PageContent::Rows& row : *rows) {
      const RECT place{.left = client.left,
                       .top = row.top - state->scroll,
                       .right = client.right,
                       .bottom = row.bottom - state->scroll};
      if (place.bottom > client.top && place.top < client.bottom) {
        InvalidateRect(window, &place, FALSE);  // (outside the window: nothing to paint)
      }
    }
    return;
  }
  if (!state->painted.has_value() || state->page->version() != state->painted) {
    InvalidateRect(window, nullptr, FALSE);
  }
}

// The tick's interval, as the page asks for it now (refresh_ms): changed only when it changes.
void follow_tick(HWND window, PageState* state) {
  if (state == nullptr) {
    return;
  }
  if (const UINT wanted = state->page->refresh_ms(); wanted != state->tick_ms) {
    state->tick_ms = wanted;
    SetTimer(window, kRefreshTimer, wanted, nullptr);
  }
}

// Paints through an off-screen bitmap so the once-a-second refresh does not flicker.
void paint(HWND window, PageState& state) {
  state.cost.began();
  PAINTSTRUCT paint_state{};
  HDC screen = BeginPaint(window, &paint_state);
  RECT client{};
  GetClientRect(window, &client);
  HDC memory = state.back.fit(screen, client.right, client.bottom);
  if (memory == nullptr) {
    EndPaint(window, &paint_state);
    state.cost.ended();
    return;
  }
  // What the page selects into the kept DC while it draws is put back after it: the DC
  // outlives this paint, and an object still selected in it could never be deleted.
  const int saved = SaveDC(memory);
  const RECT area{
      .left = client.left, .top = client.top - state.scroll, .right = client.right, .bottom = client.bottom};
  // (Asked before drawing: a change while it draws is then painted at the next tick.)
  state.painted = state.page->version();
  // Only what is to be painted is drawn into (the page may skip the rest: GetClipBox) and
  // put on the screen; the rest of the window keeps what it shows.
  const RECT& asked = paint_state.rcPaint;
  HRGN clip = CreateRectRgn(asked.left, asked.top, asked.right, asked.bottom);
  SelectClipRgn(memory, clip);
  DeleteObject(clip);
  const int content = state.page->draw(memory, area);
  BitBlt(screen, asked.left, asked.top, asked.right - asked.left, asked.bottom - asked.top, memory,
         asked.left, asked.top, SRCCOPY);
  if (saved != 0) {
    RestoreDC(memory, saved);
  }
  EndPaint(window, &paint_state);
  state.cost.ended();
  if (content != state.content) {
    state.content = content;
    update_scroll_bar(window, state);
    scroll_to(window, state, state.scroll);  // content that shrank may leave it scrolled too far
  }
}

void on_scroll_bar(HWND window, PageState& state, WPARAM request) {
  state.settle.scrolled(GetTickCount64());  // (what is under the pointer moves)
  show_ready(window, state, std::nullopt);
  const int step = std::max(visible_height(window) / kStepsPerPage, 1);
  switch (LOWORD(request)) {
    case SB_LINEUP:
      scroll_to(window, state, state.scroll - step);
      break;
    case SB_LINEDOWN:
      scroll_to(window, state, state.scroll + step);
      break;
    case SB_PAGEUP:
      scroll_to(window, state, state.scroll - visible_height(window));
      break;
    case SB_PAGEDOWN:
      scroll_to(window, state, state.scroll + visible_height(window));
      break;
    case SB_TOP:
      scroll_to(window, state, 0);
      break;
    case SB_BOTTOM:
      scroll_to(window, state, state.content);
      break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: {
      SCROLLINFO info{};
      info.cbSize = sizeof(info);
      info.fMask = SIF_TRACKPOS;
      GetScrollInfo(window, SB_VERT, &info);
      scroll_to(window, state, info.nTrackPos);
      break;
    }
    default:
      break;
  }
}

// A click (or a right click) at the place in `lparam`: the page answers it.
void clicked(HWND window, const PageState& state, LPARAM lparam, bool right) {
  SetFocus(window);
  const POINT where{.x = GET_X_LPARAM(lparam), .y = GET_Y_LPARAM(lparam)};
  if (right ? state.page->context(where) : state.page->click(where)) {
    edited(window, state);
  }
}

// A double click at the place in `lparam`: applied at once if the page says so (a
// visualizer's name), else a click like any other (a stepper's quick second press).
void double_clicked(HWND window, const PageState& state, LPARAM lparam) {
  const POINT where{.x = GET_X_LPARAM(lparam), .y = GET_Y_LPARAM(lparam)};
  if (!state.page->double_click(where)) {
    clicked(window, state, lparam, false);
    return;
  }
  state.page->apply();
  InvalidateRect(window, nullptr, FALSE);
  if (state.callback.is_valid()) {
    state.callback->on_state_changed();
  }
}

// The pointer over the page at `lparam` (WM_MOUSEMOVE), or gone from it (WM_MOUSELEAVE): what the
// page shows of it - a control's note - painted again where it changed.
void hovered(HWND window, PageState& state, UINT message, LPARAM lparam) {
  std::optional<POINT> where;
  if (message == WM_MOUSEMOVE) {
    where = POINT{.x = GET_X_LPARAM(lparam), .y = GET_Y_LPARAM(lparam)};
    if (!state.hovering) {
      TRACKMOUSEEVENT track{
          .cbSize = sizeof(TRACKMOUSEEVENT), .dwFlags = TME_LEAVE, .hwndTrack = window, .dwHoverTime = 0};
      state.hovering = TrackMouseEvent(&track) != FALSE;
    }
    // (Resting from now: in a moment a value under it may take the wheel - settle_tick.)
    state.at = where;
    state.settle.moved(where->x, where->y, GetTickCount64());
    SetTimer(window, kSettleTimer, static_cast<UINT>(pages::kSettleMs), nullptr);
  } else {
    state.hovering = false;
    state.at.reset();
  }
  for (const RECT& place : state.page->hover(where)) {
    InvalidateRect(window, &place, FALSE);
  }
  show_ready(window, state, where);
}

// The pointer has rested a while: a value under it now takes the wheel, and shows so.
void settle_tick(HWND window, const PageState& state) {
  KillTimer(window, kSettleTimer);
  if (state.hovering) {
    show_ready(window, state, state.at);
  }
}

// A press: a step button held down steps again (held_tick) until it is let go.
void pressed(HWND window, PageState& state, LPARAM lparam) {
  const POINT where{.x = GET_X_LPARAM(lparam), .y = GET_Y_LPARAM(lparam)};
  if (const std::optional<RECT> place = state.page->repeats(where); place.has_value()) {
    state.held = PageState::Held{.where = where, .place = *place, .since = GetTickCount64()};
    state.at = where;
    SetCapture(window);
    SetTimer(window, kHoldTimer, pages::kRepeatMs, nullptr);
  }
}

// Let go, or the pointer's capture lost: no more steps.
void let_go(HWND window, PageState& state) {
  if (state.held.has_value()) {
    state.held.reset();
    KillTimer(window, kHoldTimer);
    if (GetCapture() == window) {
      ReleaseCapture();
    }
  }
}

// A step button held: its steps for how long it has been held - none while the pointer is off it (as
// a scroll bar's arrow pauses).
void held_tick(HWND window, PageState& state) {
  if (!state.held.has_value()) {
    KillTimer(window, kHoldTimer);
    return;
  }
  if (!state.at.has_value() || PtInRect(&state.held->place, *state.at) == FALSE) {
    return;  // (captured, the pointer is told where it is even off the page)
  }
  const std::uint32_t steps = pages::repeat_steps(GetTickCount64() - state.held->since);
  bool changed = false;
  for (std::uint32_t step = 0; step < steps; ++step) {
    changed = state.page->click(state.held->where) || changed;
  }
  if (changed) {
    edited(window, state);
  }
}

// The wheel: the value's under the pointer once it has settled there; else the page scrolls - and then
// nothing under the pointer takes the wheel until it settles again (core/pages/value_input.h).
void wheeled(HWND window, PageState& state, WPARAM wparam, LPARAM lparam) {
  const int delta = GET_WHEEL_DELTA_WPARAM(wparam);
  POINT where{.x = GET_X_LPARAM(lparam), .y = GET_Y_LPARAM(lparam)};
  ScreenToClient(window, &where);
  const std::uint64_t now = GetTickCount64();
  if (state.page->wheel_place(where).has_value()) {
    const pages::WheelSettle::Turn turn = state.settle.turn(delta, now);
    if (turn.taken) {
      show_ready(window, state, where);  // (the value it steps, shown so)
      if (turn.steps != 0 && state.page->wheel(where, turn.steps)) {
        edited(window, state);
      }
      return;
    }
  }
  state.settle.scrolled(now);
  show_ready(window, state, std::nullopt);
  const int step = std::max(visible_height(window) / kStepsPerPage, 1);
  scroll_to(window, state, state.scroll - ((delta * step) / kWheelNotch));
}

// A timer: the page's tick, a held button's repeat, or the pointer settled.
void on_timer(HWND window, PageState* state, WPARAM timer) {
  if (timer != kHoldTimer && timer != kSettleTimer) {
    on_tick(window, state);
    follow_tick(window, state);
  } else if (state == nullptr) {
    KillTimer(window, timer);
  } else if (timer == kHoldTimer) {
    held_tick(window, *state);
  } else {
    settle_tick(window, *state);
  }
}

// The pointer: moved or gone (hovered), or a click of any kind - a left one, a right one (the page's
// menu), a double one.
void on_pointer(HWND window, PageState& state, UINT message, LPARAM lparam) {
  if (message == WM_MOUSEMOVE || message == WM_MOUSELEAVE) {
    hovered(window, state, message, lparam);
  } else if (message == WM_LBUTTONUP) {
    let_go(window, state);
  } else if (message == WM_LBUTTONDBLCLK) {
    double_clicked(window, state, lparam);
    pressed(window, state, lparam);  // (a stepper's quick second press, held)
  } else {
    clicked(window, state, lparam, message == WM_RBUTTONUP);
    if (message == WM_LBUTTONDOWN) {
      pressed(window, state, lparam);
    }
  }
}

LRESULT CALLBACK window_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  PageState* state = state_of(window);
  switch (message) {
    case WM_NCCREATE: {
      // How Windows passes it.
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr)
      const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(lparam);
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the window's own slot
      SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
      return DefWindowProcW(window, message, wparam, lparam);
    }
    case WM_NCDESTROY: {
      SetWindowLongPtrW(window, GWLP_USERDATA, 0);
      const std::unique_ptr<PageState> owned(state);  // the window owned it: freed on leaving
      return DefWindowProcW(window, message, wparam, lparam);
    }
    case WM_CREATE:
      if (ui_config_manager::g_is_dark_mode()) {
        SetWindowTheme(window, L"DarkMode_Explorer", nullptr);  // a dark scroll bar to match
      }
      SetTimer(window, kRefreshTimer, kRefreshMs, nullptr);
      return 0;
    case WM_DESTROY:
      KillTimer(window, kRefreshTimer);
      KillTimer(window, kHoldTimer);
      KillTimer(window, kSettleTimer);
      if (state != nullptr) {
        state->cost.tell(state->name);
      }
      return 0;
    case WM_TIMER:
      on_timer(window, state, wparam);
      return 0;
    case WM_ERASEBKGND:
      return 1;  // paint() covers everything
    case WM_SIZE:
      if (state != nullptr) {
        update_scroll_bar(window, *state);
        scroll_to(window, *state, state->scroll);
      }
      InvalidateRect(window, nullptr, FALSE);
      return 0;
    case WM_PAINT:
      if (state != nullptr) {
        paint(window, *state);
        return 0;
      }
      break;
    case WM_VSCROLL:
      if (state != nullptr) {
        on_scroll_bar(window, *state, wparam);
        return 0;
      }
      break;
    case WM_MOUSEWHEEL:
      if (state != nullptr) {
        wheeled(window, *state, wparam, lparam);
        return 0;
      }
      break;
    case WM_CAPTURECHANGED:
      if (state != nullptr) {
        let_go(window, *state);
      }
      return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:      // (a right click: the page's own menu there, if any - Visualizers' rows)
    case WM_LBUTTONDBLCLK:  // (a double click: applied at once, if the page says so)
    case WM_MOUSEMOVE:      // (the pointer over a control: its note)
    case WM_MOUSELEAVE:
      if (state != nullptr) {
        on_pointer(window, *state, message, lparam);
        return 0;
      }
      break;
    case WM_SETCURSOR:
      if (state != nullptr && LOWORD(lparam) == HTCLIENT) {
        POINT where{};
        GetCursorPos(&where);
        ScreenToClient(window, &where);
        SetCursor(LoadCursorW(nullptr, state->page->over_control(where) ? IDC_HAND : IDC_ARROW));
        return TRUE;
      }
      break;
    default:
      break;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

void register_window_class() {
  static const ATOM registered = [] {
    WNDCLASSEXW description{};
    description.cbSize = sizeof(description);
    description.style = CS_DBLCLKS;  // (double clicks: double_clicked)
    description.lpfnWndProc = window_procedure;
    description.hInstance = core_api::get_my_instance();
    description.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    description.lpszClassName = kWindowClass;
    return RegisterClassExW(&description);
  }();
  (void)registered;
}

}  // namespace

LivePageInstance::LivePageInstance(HWND parent, std::shared_ptr<PageContent> content,
                                   preferences_page_callback::ptr callback, const char* name)
    : content_(std::move(content)), callback_(std::move(callback)) {
  create(parent, name);
}

void LivePageInstance::create(HWND parent, const char* name) {
  register_window_class();
  RECT area{};
  GetClientRect(parent, &area);
  auto state = std::make_unique<PageState>();
  state->page = content_;
  state->callback = callback_;
  state->name = name;
  window_ =
      CreateWindowExW(WS_EX_CONTROLPARENT, kWindowClass, L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL, 0, 0,
                      area.right, area.bottom, parent, nullptr, core_api::get_my_instance(), state.get());
  if (window_ != nullptr) {
    (void)state.release();  // the window owns it now, until WM_NCDESTROY
  }
}

void LivePageInstance::apply() {
  content_->apply();
  if (window_ != nullptr) {
    InvalidateRect(window_, nullptr, FALSE);
  }
  if (callback_.is_valid()) {
    callback_->on_state_changed();
  }
}

void LivePageInstance::reset() {
  content_->restore_defaults();
  if (window_ != nullptr) {
    InvalidateRect(window_, nullptr, FALSE);
  }
  if (callback_.is_valid()) {
    callback_->on_state_changed();
  }
}

LivePageInstance::~LivePageInstance() {
  if (window_ != nullptr && IsWindow(window_) != FALSE) {
    DestroyWindow(window_);
  }
}

}  // namespace foc
