// A hosted visualiser's graphics, seen from the host: what it is told about its
// hidden window, and its finished pictures, taken where they are finished.
//
// A visualiser drawing with Direct3D (through DXGI) finishes each picture with a call
// to Present on its swap chain. That is the moment the picture is complete, and it is
// right there on the graphics card: it is copied there into a small ring of staging
// textures and read back two pictures later, when the copy is long done, so that
// neither side waits. This replaces reading the window with PrintWindow (16 to 30 ms
// a picture) for every visualiser that draws this way.
//
// A visualizer that believes nobody can see it may stop drawing: the Spectrum Analyzer
// stops when foobar2000's main window is minimized (measured: 60 new pictures a
// second, then 1-2 a second from the moment the window was minimized, for good). The
// hosted window is cloaked - real, composed by Windows, never shown - and foobar2000
// is often minimized while a cast plays. So a copy is told that its hosted window and
// foobar2000's main window are visible, not minimized and not cloaked, and Present's
// "occluded" is not passed on. Questions about other windows are answered truly.
//
// How: the copy's imports of IsIconic, IsWindowVisible, DwmGetWindowAttribute and
// CreateDXGIFactory2 are redirected (import_redirect.h); a factory made through them gets a private table of
// functions with its swap-chain creation replaced, and each swap chain it makes gets a
// private table with Present replaced. Only those objects of the copy are changed;
// nothing in Windows, the original component, or other objects.
#pragma once

#include <SDK/foobar2000.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "core/video/gpu/shared_pictures.h"

namespace foc {

// Takes the pictures presented for one hosted window.
class PictureSink {
 public:
  PictureSink() = default;
  virtual ~PictureSink() = default;
  PictureSink(const PictureSink&) = delete;
  PictureSink& operator=(const PictureSink&) = delete;
  PictureSink(PictureSink&&) = delete;
  PictureSink& operator=(PictureSink&&) = delete;

  // `height` rows of `width` 32-bit pixels, `pitch` bytes apart; blue first unless
  // `red_first`; the visualizer finished it at `finished` (a picture read back is handed
  // over a little later) and taking it began at `started`. Called on the visualiser's
  // drawing thread; must be quick.
  virtual void take(const std::byte* pixels, std::uint32_t pitch, std::uint32_t width, std::uint32_t height,
                    bool red_first, std::chrono::steady_clock::time_point finished,
                    std::chrono::steady_clock::time_point started) = 0;
  // The visualizer's graphics device was lost (removed, reset, hung): it will not draw
  // again by itself. Called on its drawing thread; must be quick.
  virtual void lost() = 0;
  // Pictures may stay on the graphics card instead (zero copy): the card this sink takes
  // them on (video::card_id), if any. A visualizer drawing with Direct3D on that card
  // then hands its pictures over there (take_shared); others as before. Asked on the
  // drawing thread; must be quick.
  [[nodiscard]] virtual std::optional<std::uint64_t> shared_card() const = 0;
  // A picture left on that card, finished at `started`. Called on the drawing thread;
  // must be quick.
  virtual void take_shared(const video::SharedPicture& picture,
                           std::chrono::steady_clock::time_point started) = 0;
  // Frames on demand: the visualizer will not draw for ask number `ask` (ask_picture's): it
  // read its clock at the next frame's time and pauses still - it keeps a schedule of its
  // own, slower than the frames (SteppedCounter::let_pass). The frame need not wait for it.
  // Called on its drawing thread; must be quick.
  virtual void unanswerable(std::uint64_t ask) = 0;
};

// The way a hosted visualizer's latest picture came (for the Render page).
enum class PictureRoute : std::uint8_t {
  None,
  Direct3dShared,      // a swap chain's picture, handed over in a shared texture
  Direct3dReadback,    // read back into memory
  Direct2dProxy,       // drawn on a texture of ours on the sink's card, handed over shared
  Direct2dReadback,    // a Direct2D window target, read back into memory
  GdiCard,             // a painted canvas, what changed uploaded, handed over shared
  GdiMemory,           // a painted canvas in memory
  OpenGlDirect,        // drawn straight into the shared texture (interop)
  OpenGlShared,        // given to Direct3D (interop), copied into the shared texture
  OpenGlReadback,      // given to Direct3D, read back into memory
  OpenGlPixelBuffers,  // read through pixel buffers into memory
  WindowRead,          // the window read (PrintWindow)
};
// A picture read from the window itself (the host does that: vis_host.cpp).
void note_window_read() noexcept;

// Counted since foobar2000 started, over all hosted visualisers.
struct GraphicsFigures {
  PictureRoute route = PictureRoute::None;  // of the latest picture
  std::uint32_t drawn_on_card = 0;          // Direct2D targets of visualizers drawing on the encoder's card
  std::uint32_t gl_contexts = 0;            // OpenGL contexts whose pictures are taken where they present
  // Questions about the hosted or the main window, answered "shown":
  std::uint64_t cloak_questions = 0;    // "is it cloaked?"
  std::uint64_t iconic_questions = 0;   // "is it minimized?"
  std::uint64_t visible_questions = 0;  // "is it visible?"
  std::uint64_t top_questions = 0;      // "which window is on top?" (answered: none)
  std::uint64_t muted = 0;              // occlusion/session/power notifications accepted, never sent
  std::uint64_t paced = 0;              // draws held back (they came faster than two per picture)
  std::uint64_t device_losses = 0;      // presents that said the graphics device was lost
  std::uint64_t answers_changed = 0;    // of those, ones whose true answer was "not shown"
  std::uint64_t swap_chains = 0;        // made by copies, and watched (and Direct2D window targets)
  std::uint64_t let_go = 0;             // of those, gone again with what was kept for them
  std::uint64_t unreadable = 0;         // finished pictures that could not be read
  std::uint64_t presents = 0;           // of watched swap chains
  std::uint64_t occlusion_hidden = 0;   // presents that said "occluded", passed on as done
  std::uint64_t present_failures = 0;   // presents that failed (device removed, reset, ...)
  std::uint32_t last_failure = 0;       // the last such result (an HRESULT)
  std::uint64_t captured = 0;           // pictures handed to a sink
  std::uint64_t shared = 0;             // of those, handed over on the graphics card
  std::uint64_t drawn_card = 0;  // the card a swap chain's device draws on (video::card_id; 0: none seen)
  // Why the last picture that could have stayed on the card did not (0: none refused;
  // see copy_graphics.cpp ShareRefused), and Windows' answer then.
  std::uint32_t share_refused = 0;
  std::uint32_t share_result = 0;
  std::uint64_t unmatched = 0;  // presents of a size no hosted window has
  std::uint32_t longest_capture_us = 0;
  // GDI painting (see copy_graphics.cpp begin_paint, scroll_window_ex): paints given more
  // than BeginPaint's share (what lies off this screen), and scrolls done in our canvas
  // alone, the strip left at the window's own edge.
  std::uint64_t paints_widened = 0;
  std::uint64_t scrolls_ours = 0;
  // GDI canvases mirrored on the card (canvas_card.h): pictures, of those with the whole
  // canvas uploaded (and why: made anew, two different scrolls, painted outside the
  // scroll, no copying within a texture), scrolls moved on the card, bytes uploaded.
  std::uint64_t canvas_pictures = 0;
  std::uint64_t canvas_whole = 0;
  std::uint64_t canvas_whole_new = 0;
  std::uint64_t canvas_whole_two_scrolls = 0;
  std::uint64_t canvas_whole_painted_outside = 0;
  std::uint64_t canvas_whole_no_overlap = 0;
  std::uint64_t canvas_whole_unrolled = 0;
  std::uint64_t canvas_moves = 0;
  std::uint64_t canvas_rolls = 0;  // whole-canvas sideways scrolls kept by rolling the mirror (nothing moved)
  std::uint64_t canvas_bytes = 0;
};

// Redirects the copy's graphics imports (see above). Call right after loading the
// copy, before any of its code runs. `main_window` is what the copy is told is
// foobar2000's main window.
void watch_copy_graphics(HMODULE copy, HWND main_window);

// The hosted window `window`, `width` x `height` pixels, whose presented pictures go
// to `sink`; a null sink stops that. A swap chain made for a window directly is
// matched by its window; one made for composition (no window of its own) by its size.
// A picture's time unless the host says otherwise: 60 a second.
inline constexpr std::chrono::microseconds kSixtyAsecond{16667};

// The picture's clock runs at `speed` times real time. Faster than real time
// (catching up), pictures are taken that much more often, and the copies' drawing
// threads (those that presented a hosted picture) have their short frame waits (50 ms
// or less) cut short, so that visualizers draw as fast as they can.
void set_picture_speed(double speed) noexcept;

// `every`: how often a picture is wanted; pictures finished more often than that are
// not taken, and a visualizer drawing more than twice as often is held back.
void set_picture_sink(HWND window, std::uint32_t width, std::uint32_t height, PictureSink* sink,
                      std::chrono::microseconds every = kSixtyAsecond);

// The hosted `window` is drawn at another size from now (its sink kept as it is, stepped
// or not): presents of a swap chain made for composition are matched by it.
void set_picture_size(HWND window, std::uint32_t width, std::uint32_t height);

// While `idle` (nothing is being cast), the visualizer in `window` is held to a couple
// of pictures a second; it is let go at once when that ends.
void set_picture_idle(HWND window, bool idle);

// When the picture of `window` is next wanted. From then on its visualizer draws one
// picture per due time (the next one `every` later, until told otherwise), released
// just early enough to finish by then - it is not left to draw pictures nobody takes.
// Any thread.
void set_picture_due(HWND window, std::chrono::steady_clock::time_point due);

// A visualizer that paints with GDI: its pictures go to a sink that takes pictures on a
// graphics card as a texture there (only what it painted is uploaded: capture/
// canvas_card.h). Off: in memory, as to any other sink (a test aid: before and after).
void set_canvas_on_card(bool on) noexcept;
// A test aid: off, OpenGL contexts met from then on are treated as on a driver that
// cannot hand pictures to Direct3D (their pictures are read through pixel buffers).
void set_gl_interop(bool on) noexcept;
// A test aid: on, an OpenGL picture is drawn straight into the shared ring's texture (one
// copy on the card less) instead of into the interop's own and copied from there. Off
// unless asked for: Intel's driver will not register the ring's textures (keyed mutex,
// NT handle) with OpenGL - wglDXRegisterObjectNV fails with ERROR_OPEN_FAILED - and no
// other card has been measured.
void set_gl_direct(bool on) noexcept;

// Frames on demand. While `stepped`, the visualizer in `window` draws one picture for
// each one asked for (ask_picture) and is held between them (never for long: a quarter
// of a second): the picture is taken where it is finished, the visualizer's frame waits
// (50 ms or less) are cut short, and it is not held for the screen. What it draws is for
// whoever steps it to say first (its clocks: VisualiserHost::step). Any thread.
void set_picture_stepped(HWND window, bool stepped);
// The visualizer that drew in the hosted `window` is gone (its element destroyed): what
// was kept for the things it drew to - staging and shared textures, and through them its
// graphics device - is let go of. A visualizer may leave such a thing alive itself (the
// Spectrum Analyzer's swap chain keeps one reference after its element is destroyed):
// its own to answer for, but nothing of ours holds on to its device any longer. Call
// only once nothing draws for that window any more.
void forget_pictures_of(HWND window);
// One picture is wanted from the stepped `window` now. Any thread. (A visualizer that
// draws on a timer of its window is to have it fired then: pacing/copy_time.h.) The ask's
// number (PictureSink::unanswerable); 0: no such window.
std::uint64_t ask_picture(HWND window);
[[nodiscard]] GraphicsFigures graphics_figures();

// At quit, once the copies' threads have ended: lets go of the graphics objects kept for
// their pictures while the graphics driver still runs (released as the process exits,
// a driver can spin forever).
void release_copy_graphics();

}  // namespace foc
