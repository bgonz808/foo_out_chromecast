#include "gl_readback.h"

#include <gl/GL.h>

#include "gl_interop.h"

namespace foc {
namespace {

using GLsizeiptr = std::ptrdiff_t;
using GLintptr = std::ptrdiff_t;

// From the OpenGL headers Windows does not ship (glext.h).
constexpr GLenum kReadFramebuffer = 0x8CA8;
constexpr GLenum kDrawFramebuffer = 0x8CA9;
constexpr GLenum kReadFramebufferBinding = 0x8CAA;
constexpr GLenum kDrawFramebufferBinding = 0x8CA6;
constexpr GLenum kRenderbuffer = 0x8D41;
constexpr GLenum kRenderbufferBinding = 0x8CA7;
constexpr GLenum kColourAttachment0 = 0x8CE0;
constexpr GLenum kFramebufferComplete = 0x8CD5;
constexpr GLenum kRgba8 = 0x8058;
constexpr GLenum kBgra = 0x80E1;
constexpr GLenum kPixelPackBuffer = 0x88EB;
constexpr GLenum kPixelPackBufferBinding = 0x88ED;
constexpr GLenum kStreamRead = 0x88E1;
constexpr GLbitfield kMapRead = 0x0001;
constexpr std::size_t kBytesPerPixel = 4;

}  // namespace

// The functions, looked up for the current context (wglGetProcAddress's are per context).
struct GlReadback::Functions {
  // OpenGL 1.1, from opengl32.dll itself.
  void(WINAPI* get_integer)(GLenum, GLint*) = nullptr;
  GLboolean(WINAPI* is_enabled)(GLenum) = nullptr;
  void(WINAPI* enable)(GLenum) = nullptr;
  void(WINAPI* disable)(GLenum) = nullptr;
  GLenum(WINAPI* get_error)() = nullptr;
  void(WINAPI* read_buffer)(GLenum) = nullptr;
  void(WINAPI* read_pixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*) = nullptr;
  void(WINAPI* pixel_store)(GLenum, GLint) = nullptr;
  PROC(WINAPI* get_proc)(LPCSTR) = nullptr;
  // Framebuffers (OpenGL 3.0).
  void(WINAPI* gen_framebuffers)(GLsizei, GLuint*) = nullptr;
  void(WINAPI* delete_framebuffers)(GLsizei, const GLuint*) = nullptr;
  void(WINAPI* bind_framebuffer)(GLenum, GLuint) = nullptr;
  void(WINAPI* framebuffer_renderbuffer)(GLenum, GLenum, GLenum, GLuint) = nullptr;
  GLenum(WINAPI* check_framebuffer)(GLenum) = nullptr;
  void(WINAPI* gen_renderbuffers)(GLsizei, GLuint*) = nullptr;
  void(WINAPI* delete_renderbuffers)(GLsizei, const GLuint*) = nullptr;
  void(WINAPI* bind_renderbuffer)(GLenum, GLuint) = nullptr;
  void(WINAPI* renderbuffer_storage)(GLenum, GLenum, GLsizei, GLsizei) = nullptr;
  void(WINAPI* blit_framebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield,
                                 GLenum) = nullptr;
  // Buffers (OpenGL 1.5, 3.0).
  void(WINAPI* gen_buffers)(GLsizei, GLuint*) = nullptr;
  void(WINAPI* delete_buffers)(GLsizei, const GLuint*) = nullptr;
  void(WINAPI* bind_buffer)(GLenum, GLuint) = nullptr;
  void(WINAPI* buffer_data)(GLenum, GLsizeiptr, const void*, GLenum) = nullptr;
  void*(WINAPI* map_buffer_range)(GLenum, GLintptr, GLsizeiptr, GLbitfield) = nullptr;
  GLboolean(WINAPI* unmap_buffer)(GLenum) = nullptr;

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
           from_library(library, "glReadPixels", read_pixels) &&
           from_library(library, "glPixelStorei", pixel_store) &&
           from_library(library, "wglGetProcAddress", get_proc) &&
           from_context("glGenFramebuffers", gen_framebuffers) &&
           from_context("glDeleteFramebuffers", delete_framebuffers) &&
           from_context("glBindFramebuffer", bind_framebuffer) &&
           from_context("glFramebufferRenderbuffer", framebuffer_renderbuffer) &&
           from_context("glCheckFramebufferStatus", check_framebuffer) &&
           from_context("glGenRenderbuffers", gen_renderbuffers) &&
           from_context("glDeleteRenderbuffers", delete_renderbuffers) &&
           from_context("glBindRenderbuffer", bind_renderbuffer) &&
           from_context("glRenderbufferStorage", renderbuffer_storage) &&
           from_context("glBlitFramebuffer", blit_framebuffer) && from_context("glGenBuffers", gen_buffers) &&
           from_context("glDeleteBuffers", delete_buffers) && from_context("glBindBuffer", bind_buffer) &&
           from_context("glBufferData", buffer_data) && from_context("glMapBufferRange", map_buffer_range) &&
           from_context("glUnmapBuffer", unmap_buffer);
  }
};

std::unique_ptr<GlReadback> GlReadback::make(std::uint32_t width, std::uint32_t height, std::string& why) {
  if (current_gl_context() == nullptr) {
    why = "no OpenGL context is current";
    return nullptr;
  }
  std::unique_ptr<GlReadback> made(
      new GlReadback());  // NOLINT(cppcoreguidelines-owning-memory): private constructor
  made->gl_ = std::make_unique<Functions>();
  made->context_ = current_gl_context();
  Functions& gl = *made->gl_;
  if (!gl.load()) {
    why = "the OpenGL driver has no framebuffers or pixel buffers";
    return nullptr;
  }
  made->width_ = width;
  made->height_ = height;
  GLint drawing = 0;
  GLint renderbuffer = 0;
  GLint packing = 0;
  gl.get_integer(kDrawFramebufferBinding, &drawing);
  gl.get_integer(kRenderbufferBinding, &renderbuffer);
  gl.get_integer(kPixelPackBufferBinding, &packing);
  gl.gen_renderbuffers(1, &made->renderbuffer_);
  gl.bind_renderbuffer(kRenderbuffer, made->renderbuffer_);
  gl.renderbuffer_storage(kRenderbuffer, kRgba8, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
  gl.bind_renderbuffer(kRenderbuffer, static_cast<GLuint>(renderbuffer));
  gl.gen_framebuffers(1, &made->framebuffer_);
  gl.bind_framebuffer(kDrawFramebuffer, made->framebuffer_);
  gl.framebuffer_renderbuffer(kDrawFramebuffer, kColourAttachment0, kRenderbuffer, made->renderbuffer_);
  const bool complete = gl.check_framebuffer(kDrawFramebuffer) == kFramebufferComplete;
  gl.bind_framebuffer(kDrawFramebuffer, static_cast<GLuint>(drawing));
  gl.gen_buffers(static_cast<GLsizei>(kBuffers), made->buffers_.data());
  const auto bytes = static_cast<GLsizeiptr>(static_cast<std::size_t>(width) * height * kBytesPerPixel);
  for (const unsigned int buffer : made->buffers_) {
    gl.bind_buffer(kPixelPackBuffer, buffer);
    gl.buffer_data(kPixelPackBuffer, bytes, nullptr, kStreamRead);
  }
  gl.bind_buffer(kPixelPackBuffer, static_cast<GLuint>(packing));
  if (!complete || gl.get_error() != GL_NO_ERROR) {
    why = "OpenGL cannot make the buffers the picture is read through";
    return nullptr;  // the destructor lets go of what was made
  }
  return made;
}

GlReadback::~GlReadback() {
  if (gl_ == nullptr || context_ == nullptr || current_gl_context() != context_) {
    return;  // its context is gone: so is what OpenGL held
  }
  const Functions& gl = *gl_;
  if (gl.delete_buffers != nullptr) {
    done();
    gl.delete_buffers(static_cast<GLsizei>(kBuffers), buffers_.data());
  }
  if (framebuffer_ != 0 && gl.delete_framebuffers != nullptr) {
    gl.delete_framebuffers(1, &framebuffer_);
  }
  if (renderbuffer_ != 0 && gl.delete_renderbuffers != nullptr) {
    gl.delete_renderbuffers(1, &renderbuffer_);
  }
}

std::optional<GlReadback::Picture> GlReadback::take(bool at_once) {
  const Functions& gl = *gl_;
  done();
  // The context's state as it was: put back afterwards.
  GLint reading = 0;
  GLint drawing = 0;
  GLint read_buffer = 0;
  GLint packing = 0;
  GLint row_length = 0;
  GLint skip_rows = 0;
  GLint skip_pixels = 0;
  gl.get_integer(kReadFramebufferBinding, &reading);
  gl.get_integer(kDrawFramebufferBinding, &drawing);
  gl.get_integer(GL_READ_BUFFER, &read_buffer);
  gl.get_integer(kPixelPackBufferBinding, &packing);
  gl.get_integer(GL_PACK_ROW_LENGTH, &row_length);
  gl.get_integer(GL_PACK_SKIP_ROWS, &skip_rows);
  gl.get_integer(GL_PACK_SKIP_PIXELS, &skip_pixels);
  const bool scissored = gl.is_enabled(GL_SCISSOR_TEST) != GL_FALSE;
  while (gl.get_error() != GL_NO_ERROR) {
    // errors of the visualizer's own, before ours
  }
  const auto width = static_cast<GLint>(width_);
  const auto height = static_cast<GLint>(height_);
  // The back buffer, turned upright on the card (OpenGL's rows run bottom up) ...
  gl.bind_framebuffer(kReadFramebuffer, 0);
  gl.read_buffer(GL_BACK);
  gl.bind_framebuffer(kDrawFramebuffer, framebuffer_);
  if (scissored) {
    gl.disable(GL_SCISSOR_TEST);
  }
  gl.blit_framebuffer(0, 0, width, height, 0, height, width, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  if (scissored) {
    gl.enable(GL_SCISSOR_TEST);
  }
  // ... and its read into a pixel buffer started: the call does not wait for it.
  gl.bind_framebuffer(kReadFramebuffer, framebuffer_);
  gl.read_buffer(kColourAttachment0);
  gl.pixel_store(GL_PACK_ROW_LENGTH, 0);
  gl.pixel_store(GL_PACK_SKIP_ROWS, 0);
  gl.pixel_store(GL_PACK_SKIP_PIXELS, 0);
  const std::size_t started = next_;
  gl.bind_buffer(kPixelPackBuffer, buffers_.at(started));
  gl.read_pixels(0, 0, width, height, kBgra, GL_UNSIGNED_BYTE, nullptr);
  pending_.at(started) = gl.get_error() == GL_NO_ERROR;
  finished_.at(started) = std::chrono::steady_clock::now();
  next_ = (next_ + 1) % kBuffers;
  // The pixels of the read started two presents ago (or of this one).
  const std::size_t oldest = at_once ? started : next_;
  std::optional<Picture> picture;
  if (pending_.at(oldest)) {
    gl.bind_buffer(kPixelPackBuffer, buffers_.at(oldest));
    const auto bytes = static_cast<GLsizeiptr>(static_cast<std::size_t>(width_) * height_ * kBytesPerPixel);
    if (const void* pixels = gl.map_buffer_range(kPixelPackBuffer, 0, bytes, kMapRead); pixels != nullptr) {
      mapped_ = oldest;
      picture = Picture{.pixels = static_cast<const std::byte*>(pixels),
                        .pitch = width_ * static_cast<std::uint32_t>(kBytesPerPixel),
                        .finished = finished_.at(oldest)};
    }
    pending_.at(oldest) = false;
  }
  gl.pixel_store(GL_PACK_ROW_LENGTH, row_length);
  gl.pixel_store(GL_PACK_SKIP_ROWS, skip_rows);
  gl.pixel_store(GL_PACK_SKIP_PIXELS, skip_pixels);
  gl.bind_buffer(kPixelPackBuffer, static_cast<GLuint>(packing));
  gl.bind_framebuffer(kReadFramebuffer, static_cast<GLuint>(reading));
  gl.bind_framebuffer(kDrawFramebuffer, static_cast<GLuint>(drawing));
  gl.read_buffer(static_cast<GLenum>(read_buffer));
  return picture;
}

void GlReadback::done() {
  if (!mapped_ || gl_ == nullptr) {
    return;
  }
  const Functions& gl = *gl_;
  GLint packing = 0;
  gl.get_integer(kPixelPackBufferBinding, &packing);
  gl.bind_buffer(kPixelPackBuffer, buffers_.at(*mapped_));
  gl.unmap_buffer(kPixelPackBuffer);
  gl.bind_buffer(kPixelPackBuffer, static_cast<GLuint>(packing));
  mapped_.reset();
}

}  // namespace foc
