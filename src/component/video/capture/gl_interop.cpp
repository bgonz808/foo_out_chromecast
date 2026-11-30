#include "gl_interop.h"

#include <Windows.h>

#include <d3d11.h>
#include <gl/GL.h>
#include <wrl/client.h>

#include <format>
#include <memory>
#include <string>

namespace foc {

namespace {

// From the OpenGL and WGL_NV_DX_interop2 specifications (not in the SDK's gl.h, which is
// OpenGL 1.1).
constexpr GLenum kReadFramebuffer = 0x8CA8;
constexpr GLenum kDrawFramebuffer = 0x8CA9;
constexpr GLenum kReadFramebufferBinding = 0x8CAA;
constexpr GLenum kDrawFramebufferBinding = 0x8CA6;
constexpr GLenum kRenderbuffer = 0x8D41;
constexpr GLenum kColourAttachment0 = 0x8CE0;
constexpr GLenum kFramebufferComplete = 0x8CD5;
constexpr GLenum kAccessWriteDiscard = 0x0002;  // WGL_ACCESS_WRITE_DISCARD_NV

// A function of the opengl32.dll the visualizer loaded; null if it is not loaded.
// NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): GetProcAddress's untyped result
template <typename Function>
Function from_opengl(const char* name) noexcept {
  HMODULE library = GetModuleHandleW(L"opengl32.dll");
  void* const found = library != nullptr ? reinterpret_cast<void*>(GetProcAddress(library, name)) : nullptr;
  return reinterpret_cast<Function>(found);
}
// NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)

}  // namespace

HGLRC current_gl_context() noexcept {
  const auto current = from_opengl<HGLRC(WINAPI*)()>("wglGetCurrentContext");
  return current != nullptr ? current() : nullptr;
}

HDC current_gl_dc() noexcept {
  const auto current = from_opengl<HDC(WINAPI*)()>("wglGetCurrentDC");
  return current != nullptr ? current() : nullptr;
}

bool make_gl_current(HDC dc, HGLRC context) noexcept {
  const auto make = from_opengl<BOOL(WINAPI*)(HDC, HGLRC)>("wglMakeCurrent");
  return make != nullptr && make(dc, context) != FALSE;
}

bool delete_gl(HGLRC context) noexcept {
  const auto erase = from_opengl<BOOL(WINAPI*)(HGLRC)>("wglDeleteContext");
  return erase != nullptr && erase(context) != FALSE;
}

void present_gl_at_once() noexcept {
  // The two functions, looked up once for each context this thread presents with.
  struct Known {
    HGLRC context = nullptr;
    BOOL(WINAPI* set)(int) = nullptr;
    int(WINAPI* get)() = nullptr;
  };
  thread_local Known known;
  HGLRC context = current_gl_context();
  if (context == nullptr) {
    return;
  }
  if (known.context != context) {
    known = Known{.context = context};
    const auto get_proc = from_opengl<PROC(WINAPI*)(LPCSTR)>("wglGetProcAddress");
    if (get_proc != nullptr) {
      // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): functions looked up by name
      void* const set = reinterpret_cast<void*>(get_proc("wglSwapIntervalEXT"));
      void* const get = reinterpret_cast<void*>(get_proc("wglGetSwapIntervalEXT"));
      known.set = reinterpret_cast<BOOL(WINAPI*)(int)>(set);
      known.get = reinterpret_cast<int(WINAPI*)()>(get);
      // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    }
  }
  if (known.set != nullptr && known.get != nullptr && known.get() != 0) {
    known.set(0);
  }
}

// The functions, looked up for the current context (wglGetProcAddress's are per context).
struct GlInterop::Functions {
  // OpenGL 1.1, from opengl32.dll itself.
  void(WINAPI* get_integer)(GLenum, GLint*) = nullptr;
  GLboolean(WINAPI* is_enabled)(GLenum) = nullptr;
  void(WINAPI* enable)(GLenum) = nullptr;
  void(WINAPI* disable)(GLenum) = nullptr;
  GLenum(WINAPI* get_error)() = nullptr;
  void(WINAPI* read_buffer)(GLenum) = nullptr;
  const GLubyte*(WINAPI* get_string)(GLenum) = nullptr;
  PROC(WINAPI* get_proc)(LPCSTR) = nullptr;
  // Framebuffers (OpenGL 3.0).
  void(WINAPI* gen_framebuffers)(GLsizei, GLuint*) = nullptr;
  void(WINAPI* delete_framebuffers)(GLsizei, const GLuint*) = nullptr;
  void(WINAPI* bind_framebuffer)(GLenum, GLuint) = nullptr;
  void(WINAPI* framebuffer_renderbuffer)(GLenum, GLenum, GLenum, GLuint) = nullptr;
  GLenum(WINAPI* check_framebuffer)(GLenum) = nullptr;
  void(WINAPI* gen_renderbuffers)(GLsizei, GLuint*) = nullptr;
  void(WINAPI* delete_renderbuffers)(GLsizei, const GLuint*) = nullptr;
  void(WINAPI* blit_framebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield,
                                 GLenum) = nullptr;
  // WGL_NV_DX_interop2.
  HANDLE(WINAPI* open_device)(void*) = nullptr;
  BOOL(WINAPI* close_device)(HANDLE) = nullptr;
  HANDLE(WINAPI* register_object)(HANDLE, void*, GLuint, GLenum, GLenum) = nullptr;
  BOOL(WINAPI* unregister_object)(HANDLE, HANDLE) = nullptr;
  BOOL(WINAPI* lock_objects)(HANDLE, GLint, HANDLE*) = nullptr;
  BOOL(WINAPI* unlock_objects)(HANDLE, GLint, HANDLE*) = nullptr;

  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): functions looked up by name
  template <typename Function>
  static bool from_library(HMODULE library, const char* name, Function& out) {
    void* const found = reinterpret_cast<void*>(GetProcAddress(library, name));
    out = reinterpret_cast<Function>(found);
    return out != nullptr;
  }
  template <typename Function>
  bool from_context(const char* name, Function& out) const {
    void* const found = reinterpret_cast<void*>(get_proc(name));
    out = reinterpret_cast<Function>(found);
    return out != nullptr;
  }
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)

  [[nodiscard]] bool load() {
    HMODULE library = GetModuleHandleW(L"opengl32.dll");
    return library != nullptr && from_library(library, "glGetIntegerv", get_integer) &&
           from_library(library, "glIsEnabled", is_enabled) && from_library(library, "glEnable", enable) &&
           from_library(library, "glDisable", disable) && from_library(library, "glGetError", get_error) &&
           from_library(library, "glReadBuffer", read_buffer) &&
           from_library(library, "glGetString", get_string) &&
           from_library(library, "wglGetProcAddress", get_proc) &&
           from_context("glGenFramebuffers", gen_framebuffers) &&
           from_context("glDeleteFramebuffers", delete_framebuffers) &&
           from_context("glBindFramebuffer", bind_framebuffer) &&
           from_context("glFramebufferRenderbuffer", framebuffer_renderbuffer) &&
           from_context("glCheckFramebufferStatus", check_framebuffer) &&
           from_context("glGenRenderbuffers", gen_renderbuffers) &&
           from_context("glDeleteRenderbuffers", delete_renderbuffers) &&
           from_context("glBlitFramebuffer", blit_framebuffer) &&
           from_context("wglDXOpenDeviceNV", open_device) &&
           from_context("wglDXCloseDeviceNV", close_device) &&
           from_context("wglDXRegisterObjectNV", register_object) &&
           from_context("wglDXUnregisterObjectNV", unregister_object) &&
           from_context("wglDXLockObjectsNV", lock_objects) &&
           from_context("wglDXUnlockObjectsNV", unlock_objects);
  }
};

std::unique_ptr<GlInterop> GlInterop::make(ID3D11Device& device, UINT width, UINT height, std::string& why) {
  if (current_gl_context() == nullptr) {
    why = "no OpenGL context is current";
    return nullptr;
  }
  std::unique_ptr<GlInterop> made(
      new GlInterop());  // NOLINT(cppcoreguidelines-owning-memory): private constructor
  made->gl_ = std::make_unique<Functions>();
  made->context_ = current_gl_context();
  Functions& gl = *made->gl_;
  if (!gl.load()) {
    why = "the OpenGL driver has no Direct3D interop (WGL_NV_DX_interop2) or framebuffers";
    return nullptr;
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): GL's strings are bytes
  const auto* renderer = reinterpret_cast<const char*>(gl.get_string(GL_RENDERER));
  made->renderer_ = renderer != nullptr ? renderer : "";
  made->width_ = width;
  made->height_ = height;
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags =
      static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
  if (device.CreateTexture2D(&description, nullptr, made->texture_.GetAddressOf()) < 0) {
    why = "the texture could not be made";
    return nullptr;
  }
  made->d3d_ = &device;
  made->device_ = gl.open_device(&device);
  if (made->device_ == nullptr) {
    why = "the interop does not take this Direct3D device (another graphics card?)";
    return nullptr;
  }
  gl.gen_renderbuffers(1, &made->renderbuffer_);
  made->object_ = gl.register_object(made->device_, made->texture_.Get(), made->renderbuffer_, kRenderbuffer,
                                     kAccessWriteDiscard);
  if (made->object_ == nullptr) {
    why = "the texture could not be registered with OpenGL";
    return nullptr;  // the destructor lets go of the rest
  }
  // The framebuffer over it, checked while OpenGL holds the texture.
  GLint drawing = 0;
  gl.get_integer(kDrawFramebufferBinding, &drawing);
  gl.gen_framebuffers(1, &made->framebuffer_);
  bool complete = false;
  if (gl.lock_objects(made->device_, 1, &made->object_) != FALSE) {
    gl.bind_framebuffer(kDrawFramebuffer, made->framebuffer_);
    gl.framebuffer_renderbuffer(kDrawFramebuffer, kColourAttachment0, kRenderbuffer, made->renderbuffer_);
    complete = gl.check_framebuffer(kDrawFramebuffer) == kFramebufferComplete;
    gl.bind_framebuffer(kDrawFramebuffer, static_cast<GLuint>(drawing));
    gl.unlock_objects(made->device_, 1, &made->object_);
  }
  if (!complete) {
    why = "OpenGL cannot draw into the registered texture";
    return nullptr;
  }
  return made;
}

GlInterop::~GlInterop() {
  if (gl_ == nullptr || context_ == nullptr || current_gl_context() != context_) {
    return;  // its context is gone: so is what OpenGL held
  }
  const Functions& gl = *gl_;
  for (Direct& direct : direct_) {
    forget(direct);
  }
  if (framebuffer_ != 0 && gl.delete_framebuffers != nullptr) {
    gl.delete_framebuffers(1, &framebuffer_);
  }
  if (object_ != nullptr && gl.unregister_object != nullptr) {
    gl.unregister_object(device_, object_);
  }
  if (renderbuffer_ != 0 && gl.delete_renderbuffers != nullptr) {
    gl.delete_renderbuffers(1, &renderbuffer_);
  }
  if (device_ != nullptr && gl.close_device != nullptr) {
    gl.close_device(device_);
  }
}

bool GlInterop::take() {
  return blit(object_, framebuffer_);
}

// With its context current: what OpenGL holds for a texture given to take_into() goes.
void GlInterop::forget(Direct& direct) {
  const Functions& gl = *gl_;
  if (direct.framebuffer != 0) {
    gl.delete_framebuffers(1, &direct.framebuffer);
  }
  if (direct.object != nullptr) {
    gl.unregister_object(device_, direct.object);
  }
  if (direct.renderbuffer != 0) {
    gl.delete_renderbuffers(1, &direct.renderbuffer);
  }
  direct = Direct{};
}

bool GlInterop::take_into(ID3D11Texture2D& into) {
  const Functions& gl = *gl_;
  const Direct* target = nullptr;
  for (const Direct& known : direct_) {
    if (known.texture == &into) {
      target = &known;
    }
  }
  if (target == nullptr) {
    Direct& fresh = direct_.at(next_direct_);
    next_direct_ = (next_direct_ + 1) % kDirect;
    forget(fresh);
    GLint drawing = 0;
    gl.get_integer(kDrawFramebufferBinding, &drawing);
    gl.gen_renderbuffers(1, &fresh.renderbuffer);
    fresh.object = gl.register_object(device_, &into, fresh.renderbuffer, kRenderbuffer, kAccessWriteDiscard);
    bool complete = false;
    if (fresh.object == nullptr) {
      refused_ = std::format("registering it failed (error {:#x})", GetLastError());
    } else {
      gl.gen_framebuffers(1, &fresh.framebuffer);
      if (gl.lock_objects(device_, 1, &fresh.object) == FALSE) {
        refused_ = std::format("locking it failed (error {:#x})", GetLastError());
      } else {
        gl.bind_framebuffer(kDrawFramebuffer, fresh.framebuffer);
        gl.framebuffer_renderbuffer(kDrawFramebuffer, kColourAttachment0, kRenderbuffer, fresh.renderbuffer);
        const GLenum status = gl.check_framebuffer(kDrawFramebuffer);
        complete = status == kFramebufferComplete;
        if (!complete) {
          refused_ = std::format("its framebuffer is not complete (status {:#x})", status);
        }
        gl.bind_framebuffer(kDrawFramebuffer, static_cast<GLuint>(drawing));
        gl.unlock_objects(device_, 1, &fresh.object);
      }
    }
    if (!complete) {
      forget(fresh);
      return false;
    }
    fresh.texture = &into;
    target = &fresh;
  }
  return blit(target->object, target->framebuffer);
}

// The back buffer into the texture OpenGL knows as `object`, through `framebuffer`.
bool GlInterop::blit(HANDLE object, unsigned int framebuffer) {
  const Functions& gl = *gl_;
  // The context's state as it was: put back afterwards.
  GLint reading = 0;
  GLint drawing = 0;
  GLint read_buffer = 0;
  gl.get_integer(kReadFramebufferBinding, &reading);
  gl.get_integer(kDrawFramebufferBinding, &drawing);
  gl.get_integer(GL_READ_BUFFER, &read_buffer);
  const bool scissored = gl.is_enabled(GL_SCISSOR_TEST) != GL_FALSE;
  while (gl.get_error() != GL_NO_ERROR) {
    // errors of the visualizer's own, before ours
  }
  if (gl.lock_objects(device_, 1, &object) == FALSE) {
    refused_ = std::format("locking it failed (error {:#x})", GetLastError());
    return false;
  }
  gl.bind_framebuffer(kReadFramebuffer, 0);  // the window's own: the back buffer
  gl.read_buffer(GL_BACK);
  gl.bind_framebuffer(kDrawFramebuffer, framebuffer);
  if (scissored) {
    gl.disable(GL_SCISSOR_TEST);
  }
  const auto width = static_cast<GLint>(width_);
  const auto height = static_cast<GLint>(height_);
  // OpenGL's rows run bottom up, Direct3D's top down: turned over on the way.
  gl.blit_framebuffer(0, 0, width, height, 0, height, width, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  const GLenum error = gl.get_error();
  const bool blitted = error == GL_NO_ERROR;
  if (!blitted) {
    refused_ = std::format("the drawing failed (OpenGL error {:#x})", error);
  }
  if (scissored) {
    gl.enable(GL_SCISSOR_TEST);
  }
  gl.bind_framebuffer(kReadFramebuffer, static_cast<GLuint>(reading));
  gl.bind_framebuffer(kDrawFramebuffer, static_cast<GLuint>(drawing));
  gl.read_buffer(static_cast<GLenum>(read_buffer));
  gl.unlock_objects(device_, 1, &object);
  return blitted;
}

}  // namespace foc
