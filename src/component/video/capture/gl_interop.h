// An OpenGL visualizer's pictures, taken where it presents them (its SwapBuffers): its
// back buffer drawn, upright, into a Direct3D texture through WGL_NV_DX_interop2, so the
// picture goes on as any Direct3D visualizer's does (copy_graphics.cpp: shared with the
// encoder's card, or read back for a sink that takes pictures in memory). No reading
// back of OpenGL's own, no waiting for the card.
//
// The OpenGL functions are looked up in the opengl32.dll the visualizer loaded: the
// component does not load OpenGL itself.
#pragma once

#include <Windows.h>

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <memory>
#include <string>

#include "core/attributes.h"

namespace foc {

// The OpenGL context current on this thread and the device context it draws to; null if
// none, or OpenGL is not loaded.
[[nodiscard]] HGLRC current_gl_context() noexcept;
[[nodiscard]] HDC current_gl_dc() noexcept;
// wglMakeCurrent and wglDeleteContext, from the loaded opengl32.dll; false if it is not
// loaded (or the call fails).
bool make_gl_current(HDC dc, HGLRC context) noexcept;
bool delete_gl(HGLRC context) noexcept;
// With an OpenGL context current: presenting does not wait for the screen, whatever the
// visualizer set (nobody sees a hosted window, and the wait is long: 28 ms of a hidden
// window's every frame, measured). Nothing if the driver has no say in it
// (WGL_EXT_swap_control).
void present_gl_at_once() noexcept;

class GlInterop {
 public:
  // With the OpenGL context that is current on this thread: a texture of `width` x
  // `height` on `device` that the context can draw into. Null, with `why`, if this
  // context or driver cannot (no interop, another graphics card, ...).
  [[nodiscard]] static std::unique_ptr<GlInterop> make(ID3D11Device& device, UINT width, UINT height,
                                                       std::string& why);
  // With its context current: lets go of what OpenGL holds.
  ~GlInterop();
  GlInterop(const GlInterop&) = delete;
  GlInterop& operator=(const GlInterop&) = delete;
  GlInterop(GlInterop&&) = delete;
  GlInterop& operator=(GlInterop&&) = delete;

  // With its context current, before SwapBuffers: the back buffer into texture(),
  // upright. The context's own state is left as it was. False if it could not.
  [[nodiscard]] bool take();
  // The same into `into`, a texture on device() (one of a shared ring's: the picture is
  // then where it is handed over, with no copy after). The first time for a texture it
  // is registered with OpenGL; false if that, or the drawing, could not be done.
  [[nodiscard]] bool take_into(ID3D11Texture2D& into);
  [[nodiscard]] ID3D11Device& device() const noexcept { return *d3d_.Get(); }
  // Why take() or take_into() last said no.
  [[nodiscard]] std::string refused() const { return refused_; }

  [[nodiscard]] const Microsoft::WRL::ComPtr<ID3D11Texture2D>& texture() const noexcept FOC_LIFETIMEBOUND {
    return texture_;
  }
  [[nodiscard]] UINT width() const noexcept { return width_; }
  [[nodiscard]] UINT height() const noexcept { return height_; }
  // The renderer OpenGL names (for the events).
  [[nodiscard]] const std::string& renderer() const noexcept FOC_LIFETIMEBOUND { return renderer_; }

 private:
  GlInterop() = default;
  struct Functions;

  std::unique_ptr<Functions> gl_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_;
  // A texture given to take_into(), as OpenGL knows it.
  struct Direct {
    ID3D11Texture2D* texture = nullptr;
    HANDLE object = nullptr;
    unsigned int renderbuffer = 0;
    unsigned int framebuffer = 0;
  };
  static constexpr std::size_t kDirect = 4;
  [[nodiscard]] bool blit(HANDLE object, unsigned int framebuffer);
  void forget(Direct& direct);

  Microsoft::WRL::ComPtr<ID3D11Device> d3d_;
  std::array<Direct, kDirect> direct_{};
  std::size_t next_direct_ = 0;
  std::string refused_;
  HANDLE device_ = nullptr;  // the interop's for the Direct3D device
  HANDLE object_ = nullptr;  // the texture, registered with OpenGL
  HGLRC context_ = nullptr;  // the context it was made with: what OpenGL holds is let go only in it
  unsigned int renderbuffer_ = 0;
  unsigned int framebuffer_ = 0;
  UINT width_ = 0;
  UINT height_ = 0;
  std::string renderer_;
};

}  // namespace foc
