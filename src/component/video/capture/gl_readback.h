// An OpenGL visualizer's pictures where the driver cannot hand them to Direct3D
// (gl_interop.h: no WGL_NV_DX_interop2): its back buffer read into memory through pixel
// buffers, asynchronously - the read is started at one present and its pixels taken two
// presents later, when the card has long finished, so the visualizer's thread never
// waits for the card. (Frames on demand take the picture just read: that waits.)
//
// The OpenGL functions are looked up in the opengl32.dll the visualizer loaded.
#pragma once

#include <Windows.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace foc {

class GlReadback {
 public:
  // With the OpenGL context that is current on this thread: for pictures of `width` x
  // `height`. Null, with `why`, if this context cannot (no framebuffers, no pixel buffers).
  [[nodiscard]] static std::unique_ptr<GlReadback> make(std::uint32_t width, std::uint32_t height,
                                                        std::string& why);
  // With its context current: lets go of what OpenGL holds.
  ~GlReadback();
  GlReadback(const GlReadback&) = delete;
  GlReadback& operator=(const GlReadback&) = delete;
  GlReadback(GlReadback&&) = delete;
  GlReadback& operator=(GlReadback&&) = delete;

  struct Picture {
    const std::byte* pixels = nullptr;  // blue first, top row first; until done()
    std::uint32_t pitch = 0;
    std::chrono::steady_clock::time_point finished;  // when it was presented
  };
  // With its context current, before SwapBuffers: starts reading the back buffer, and
  // gives the picture whose read was started two presents ago - or, `at_once`, this
  // one. None while there is none yet (or it could not be read). The context's own
  // state is left as it was. After a picture: done().
  [[nodiscard]] std::optional<Picture> take(bool at_once);
  void done();

  [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
  [[nodiscard]] std::uint32_t height() const noexcept { return height_; }

 private:
  static constexpr std::size_t kBuffers = 3;
  GlReadback() = default;
  struct Functions;

  std::unique_ptr<Functions> gl_;
  std::array<unsigned int, kBuffers> buffers_{};
  std::array<bool, kBuffers> pending_{};
  std::array<std::chrono::steady_clock::time_point, kBuffers> finished_{};
  std::size_t next_ = 0;
  std::optional<std::size_t> mapped_;
  HGLRC context_ = nullptr;        // the context it was made with
  unsigned int renderbuffer_ = 0;  // the picture upright (OpenGL's rows run bottom up)
  unsigned int framebuffer_ = 0;
  std::uint32_t width_ = 0;
  std::uint32_t height_ = 0;
};

}  // namespace foc
