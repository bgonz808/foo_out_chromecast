// A GDI visualizer's picture on the graphics card. Its painting goes to a canvas of
// ours in memory (copy_graphics.cpp); here that canvas is mirrored in a texture, kept
// up to date with only what happened since the last picture: what was painted is
// uploaded (a scrolling spectrogram paints one column), and what was scrolled is moved
// on the card. The mirror is then handed over like any Direct3D visualizer's picture
// (video::SharedPictureRing): the whole canvas is never copied in memory, compared or
// uploaded again.
//
// A scroll of the whole canvas sideways (a spectrogram's, every frame) moves nothing:
// the mirror is kept round and round - its columns rolled, the new strip painted where
// the oldest was - and is put straight as it is copied to be handed over, which it is
// anyway. Moved within the mirror instead (a copy onto itself, 17.6 MB at 2160p, every
// frame), Intel's driver made a buffer the mirror's size for it, anew every five
// seconds: 4,500 page faults each time, ~900 a second (measured 2026-12-03: gone with
// the canvas in memory, which costs twice the cycles; not with the Spectrum Analyzer,
// drawn by Direct3D into the same ring). Every other scroll (a part of the window, up or
// down) is moved on the card by way of a texture of our own (the scratch): the moved
// pixels copied out, then back where they land - never a copy of the mirror onto
// itself. The roll is a qualified case of that (the whole window, sideways), raised with
// the user (2026-12-03); set_rolling(false) moves those by the scratch too (a test aid).
//
// What was painted goes up straight (UpdateSubresource). (Tried and dropped, 2026-12-03:
// by way of a small texture of our own mapped with WRITE_DISCARD and copied on the card
// - no better for a spectrogram's strip, and for a visualizer that paints everything
// each frame the driver made a 17.7 MB texture anew every frame, hundreds held at once:
// 9 to 28 GB, 100,000 page faults a second.)
#pragma once

#include <Windows.h>

#include <d3d11.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <optional>

#include "shared_pictures.h"

namespace foc {

class CanvasCard {
 public:
  // What went up to the card, counted (taken and emptied by take_figures()).
  struct Figures {
    std::uint64_t pictures = 0;               // brought up to date and handed over
    std::uint64_t whole = 0;                  // of those, with the whole canvas uploaded, because:
    std::uint64_t whole_new = 0;              //   the canvas or the mirror was made anew
    std::uint64_t whole_two_scrolls = 0;      //   two different scrolls since the last picture
    std::uint64_t whole_painted_outside = 0;  //  painted outside what then scrolled
    std::uint64_t whole_no_overlap = 0;       //   the card cannot copy within one texture
    std::uint64_t whole_unrolled = 0;         //   another scroll, the mirror rolled
    std::uint64_t moves = 0;                  // scrolls moved on the card (by way of the scratch)
    std::uint64_t moves_onto_itself = 0;      // of those, copied within the mirror (no scratch to be had)
    std::uint64_t rolls = 0;                  // scrolls done by rolling the mirror (nothing copied)
    std::uint64_t uploads = 0;                // uploads, whole or not
    std::uint64_t bytes = 0;                  // uploaded
  };
  [[nodiscard]] Figures take_figures() noexcept { return std::exchange(figures_, Figures{}); }

  // What happened to the canvas since the last picture, in the order it happened, in
  // the canvas's own pixels. Nothing of Direct3D is called: these only take note.
  void painted(const RECT& area) noexcept;
  // The pixels of `area` moved by (dx, dy), as far as they land inside `limit`.
  void scrolled(const RECT& area, const RECT& limit, int dx, int dy) noexcept;
  // The canvas is another one (made again): everything is to be uploaded.
  void everything() noexcept {
    whole_ = true;
    why_ = Why::New;
  }

  // Brings the mirror on `device` up to date from the canvas (`bits`: `width` x
  // `height` pixels of 32 bits, blue first, top row first) and hands it over. None if
  // it cannot be done here: the picture then goes the way it did, in memory.
  [[nodiscard]] std::optional<video::SharedPicture> put(ID3D11Device& device, const std::byte* bits,
                                                        int width, int height);

  // A test aid: whole-window sideways scrolls rolled (the default) or moved like the rest.
  static void set_rolling(bool on) noexcept;

 private:
  [[nodiscard]] bool fit(ID3D11Device& device, int width, int height);
  // `area` of the canvas into the mirror at `to_left` (none: where it is in the canvas).
  void upload(const std::byte* bits, const RECT& area, LONG to_left = -1);
  // `area` of the canvas where it is in the mirror (rolled: in one piece or two).
  void place(const std::byte* bits, const RECT& area);
  void roll_or_unroll(const RECT& canvas, int width);
  void upload_whole(const std::byte* bits, const RECT& canvas);
  // False: it could not be moved on the card (everything goes up instead).
  [[nodiscard]] bool move_on_card(const std::byte* bits, const RECT& canvas);
  // The scratch at least this size (half as large again when it grows, at most the canvas).
  [[nodiscard]] bool scratch_for(int width, int height);

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> mirror_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> scratch_;  // a scroll's pixels, on their way back into the mirror
  int scratch_width_ = 0;
  int scratch_height_ = 0;
  LONG roll_ = 0;  // the mirror's column of the canvas's first (0 to width - 1)
  video::SharedPictureRing ring_;
  int width_ = 0;
  int height_ = 0;
  bool overlap_ = false;  // the card copies within one texture (a scroll)
  bool cannot_ = false;   // the device cannot share textures: not tried again
  // Since the last picture: everything (then nothing else counts); or one scroll - or
  // several of the same area, added up - and after it what was painted.
  bool whole_ = true;
  enum class Why : std::uint8_t { New, TwoScrolls, PaintedOutside, NoOverlap, Unrolled };
  Why why_ = Why::New;  // the whole canvas goes up
  bool moved_ = false;
  RECT moved_area_{};
  RECT moved_limit_{};
  int dx_ = 0;
  int dy_ = 0;
  RECT dirty_{};  // empty: nothing painted
  Figures figures_;
};

}  // namespace foc
