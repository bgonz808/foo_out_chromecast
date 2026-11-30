// A GDI visualizer's picture on the graphics card. Its painting goes to a canvas of
// ours in memory (copy_graphics.cpp); here that canvas is mirrored in a texture, kept
// up to date with only what happened since the last picture: what was painted is
// uploaded (a scrolling spectrogram paints one column), and what was scrolled is moved
// on the card. The mirror is then handed over like any Direct3D visualizer's picture
// (video::SharedPictureRing): the whole canvas is never copied in memory, compared or
// uploaded again.
#pragma once

#include <Windows.h>

#include <d3d11.h>
#include <wrl/client.h>

#include <cstddef>
#include <optional>

#include "core/video/gpu/shared_pictures.h"

namespace foc {

class CanvasCard {
 public:
  // What happened to the canvas since the last picture, in the order it happened, in
  // the canvas's own pixels. Nothing of Direct3D is called: these only take note.
  void painted(const RECT& area) noexcept;
  // The pixels of `area` moved by (dx, dy), as far as they land inside `limit`.
  void scrolled(const RECT& area, const RECT& limit, int dx, int dy) noexcept;
  // The canvas is another one (made again): everything is to be uploaded.
  void everything() noexcept { whole_ = true; }

  // Brings the mirror on `device` up to date from the canvas (`bits`: `width` x
  // `height` pixels of 32 bits, blue first, top row first) and hands it over. None if
  // it cannot be done here: the picture then goes the way it did, in memory.
  [[nodiscard]] std::optional<video::SharedPicture> put(ID3D11Device& device, const std::byte* bits,
                                                        int width, int height);

 private:
  [[nodiscard]] bool fit(ID3D11Device& device, int width, int height);
  void upload(const std::byte* bits, const RECT& area);

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> mirror_;
  video::SharedPictureRing ring_;
  int width_ = 0;
  int height_ = 0;
  bool overlap_ = false;  // the card copies within one texture (a scroll)
  bool cannot_ = false;   // the device cannot share textures: not tried again
  // Since the last picture: everything (then nothing else counts); or one scroll - or
  // several of the same area, added up - and after it what was painted.
  bool whole_ = true;
  bool moved_ = false;
  RECT moved_area_{};
  RECT moved_limit_{};
  int dx_ = 0;
  int dy_ = 0;
  RECT dirty_{};  // empty: nothing painted
};

}  // namespace foc
