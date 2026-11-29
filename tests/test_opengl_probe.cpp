// What OpenGL does a visualizer get here? A probe, run only when asked:
//
//     FOC_GL_PROBE=<file> foc_tests opengl_probe
//
// Makes a window that is never shown, gives it an OpenGL context as projectM does
// (ChoosePixelFormat, SetPixelFormat, wglCreateContext), and writes to <file> the
// renderer, its version, and whether the extensions a capture would use are there
// (WGL_NV_DX_interop2: drawing into a Direct3D texture; framebuffer blits; pixel buffer
// objects). Run on another desktop it says what a hosted visualizer gets there.
#include <Windows.h>

#include <gl/GL.h>

#include <array>
#include <fstream>
#include <iostream>
#include <string>

#include "testing.h"

namespace {

std::string environment(const char* name) {
  constexpr DWORD kLongest = 1024;
  std::array<char, kLongest> text{};
  const DWORD length = GetEnvironmentVariableA(name, text.data(), kLongest);
  return length == 0 || length >= kLongest ? std::string() : std::string(text.data(), length);
}

std::string text_of(GLenum what) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): GL's strings are bytes
  const auto* text = reinterpret_cast<const char*>(glGetString(what));
  return text != nullptr ? std::string(text) : std::string("(none)");
}

bool has(const char* function) {
  return wglGetProcAddress(function) != nullptr;
}

FOC_TEST(opengl_probe) {
  const std::string out = environment("FOC_GL_PROBE");
  if (out.empty()) {
    std::cout << "  (FOC_GL_PROBE not set: skipped)\n";
    return;
  }
  std::ofstream file(out);
  auto* const instance = GetModuleHandleW(nullptr);
  WNDCLASSW kind{};
  kind.style = CS_OWNDC;
  kind.lpfnWndProc = DefWindowProcW;
  kind.hInstance = instance;
  kind.lpszClassName = L"foc_gl_probe";
  RegisterClassW(&kind);
  constexpr int kSide = 256;
  HWND window = CreateWindowExW(0, kind.lpszClassName, L"", WS_POPUP, 0, 0, kSide, kSide, nullptr, nullptr,
                                instance, nullptr);  // never shown
  HDC dc = window != nullptr ? GetDC(window) : nullptr;
  PIXELFORMATDESCRIPTOR wanted{};
  wanted.nSize = sizeof(wanted);
  wanted.nVersion = 1;
  wanted.dwFlags = static_cast<DWORD>(PFD_DRAW_TO_WINDOW) | static_cast<DWORD>(PFD_SUPPORT_OPENGL) |
                   static_cast<DWORD>(PFD_DOUBLEBUFFER);
  wanted.iPixelType = PFD_TYPE_RGBA;
  constexpr BYTE kColourBits = 32;
  constexpr BYTE kDepthBits = 24;
  wanted.cColorBits = kColourBits;
  wanted.cDepthBits = kDepthBits;
  const int format = dc != nullptr ? ChoosePixelFormat(dc, &wanted) : 0;
  HGLRC context = format != 0 && SetPixelFormat(dc, format, &wanted) != 0 ? wglCreateContext(dc) : nullptr;
  if (context == nullptr || wglMakeCurrent(dc, context) == 0) {
    file << "no OpenGL context (error " << GetLastError() << ")\n";
    std::cout << "  no OpenGL context\n";
  } else {
    file << "vendor: " << text_of(GL_VENDOR) << "\nrenderer: " << text_of(GL_RENDERER)
         << "\nversion: " << text_of(GL_VERSION)
         << "\nWGL_NV_DX_interop2 (wglDXOpenDeviceNV): " << (has("wglDXOpenDeviceNV") ? "yes" : "no")
         << "\nframebuffer blit (glBlitFramebuffer): " << (has("glBlitFramebuffer") ? "yes" : "no")
         << "\npixel buffer objects (glMapBuffer): " << (has("glMapBuffer") ? "yes" : "no") << '\n';
    std::cout << "  renderer: " << text_of(GL_RENDERER) << ", version " << text_of(GL_VERSION) << '\n';
    wglMakeCurrent(nullptr, nullptr);
  }
  if (context != nullptr) {
    wglDeleteContext(context);
  }
  if (dc != nullptr) {
    ReleaseDC(window, dc);
  }
  if (window != nullptr) {
    DestroyWindow(window);
  }
  FOC_CHECK(true);
}

}  // namespace
