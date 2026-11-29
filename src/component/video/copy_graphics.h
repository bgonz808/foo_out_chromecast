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
// The hosted window is cloaked: real, composed by Windows, never shown. A visualiser
// that asks whether its window is cloaked, or is told by Present that it is not
// visible, may stop drawing. For hosted windows only, it is told "not cloaked", and
// Present's "occluded" is not passed on.
//
// How: the copy's imports of DwmGetWindowAttribute and CreateDXGIFactory2 are
// redirected (import_redirect.h); a factory made through them gets a private table of
// functions with its swap-chain creation replaced, and each swap chain it makes gets a
// private table with Present replaced. Only those objects of the copy are changed;
// nothing in Windows, the original component, or other objects.
#pragma once

#include <SDK/foobar2000.h>

#include <cstddef>
#include <cstdint>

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
  // `red_first`. Called on the visualiser's drawing thread; must be quick.
  virtual void take(const std::byte* pixels, std::uint32_t pitch, std::uint32_t width, std::uint32_t height,
                    bool red_first) = 0;
};

// Counted since foobar2000 started, over all hosted visualisers.
struct GraphicsFigures {
  std::uint64_t cloak_questions = 0;   // "is my window cloaked?" - answered "no" for hosted windows
  std::uint64_t swap_chains = 0;       // made by copies, and watched
  std::uint64_t presents = 0;          // of watched swap chains
  std::uint64_t occlusion_hidden = 0;  // presents that said "occluded", passed on as done
  std::uint64_t captured = 0;          // pictures handed to a sink
  std::uint64_t unmatched = 0;         // presents of a size no hosted window has
  std::uint32_t longest_capture_us = 0;
};

// Redirects the copy's graphics imports (see above). Call right after loading the
// copy, before any of its code runs.
void watch_copy_graphics(HMODULE copy);

// The hosted window `window`, `width` x `height` pixels, whose presented pictures go
// to `sink`; a null sink stops that. A swap chain made for a window directly is
// matched by its window; one made for composition (no window of its own) by its size.
void set_picture_sink(HWND window, std::uint32_t width, std::uint32_t height, PictureSink* sink);

[[nodiscard]] GraphicsFigures graphics_figures();

}  // namespace foc
