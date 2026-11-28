// COM and Media Foundation for as long as an object of this class lives, on the
// thread that made it. A thread that already uses COM in another mode keeps its own;
// only what was started here is stopped.
#pragma once

#include <Windows.h>

#include <mfapi.h>
#include <objbase.h>

namespace foc::video {

class MediaFoundation {
 public:
  MediaFoundation() : com_(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), started_(MFStartup(MF_VERSION)) {}
  ~MediaFoundation() {
    if (started_ >= 0) {
      MFShutdown();
    }
    if (com_ >= 0) {
      CoUninitialize();
    }
  }
  MediaFoundation(const MediaFoundation&) = delete;
  MediaFoundation& operator=(const MediaFoundation&) = delete;
  MediaFoundation(MediaFoundation&&) = delete;
  MediaFoundation& operator=(MediaFoundation&&) = delete;

  [[nodiscard]] bool ready() const noexcept { return started_ >= 0; }

 private:
  HRESULT com_;
  HRESULT started_;
};

}  // namespace foc::video
