// The picture made on a graphics card when the encoder is not a card's (the software
// encoder): the layout composed and the colours converted there, the NV12 picture then read
// back once - 3.1 MB a 1080p picture where the BGRA one is 8.3 - for the encoder to take
// from memory. Measured before (2026-12-05): with the software encoder the layout was lost
// and every picture was copied whole in memory and converted on the processor (route
// planner, docs/video-backlog.md: step 3).
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace foc::video {

// A graphics device of our own on `card` (card_id), made as the encoders' are: video
// support (the converter's video processor), BGRA (Direct2D: the layout), guarded for use
// from more than one thread. Null if it could not be made.
[[nodiscard]] Microsoft::WRL::ComPtr<ID3D11Device> make_work_device(std::uint64_t card);

// NV12 pictures of one size read back from their card into memory - the brightness rows,
// then the colour rows, each `width` bytes, one after another (as VideoEncoder takes them).
class Nv12Readback {
 public:
  Nv12Readback(ID3D11Device& device, std::uint32_t width, std::uint32_t height);
  ~Nv12Readback() = default;
  Nv12Readback(const Nv12Readback&) = delete;
  Nv12Readback& operator=(const Nv12Readback&) = delete;
  Nv12Readback(Nv12Readback&&) = delete;
  Nv12Readback& operator=(Nv12Readback&&) = delete;

  // `picture` (NV12, on the device, of the size given) into `out` (sized to fit, its room
  // kept from picture to picture). False if it could not be read.
  [[nodiscard]] bool read(ID3D11Texture2D& picture, std::vector<std::byte>& out);

 private:
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;  // the processor can read it (made at the first read)
  std::uint32_t width_;
  std::uint32_t height_;
};

// Small B8G8R8A8 pictures read back from their card a picture late, never waiting for the
// card: each read() queues a copy of the picture given and takes the copy queued by the
// read() before - if the card has finished it (otherwise nothing, and nothing new queued).
class LateReadback {
 public:
  explicit LateReadback(ID3D11Device& device);
  ~LateReadback() = default;
  LateReadback(const LateReadback&) = delete;
  LateReadback& operator=(const LateReadback&) = delete;
  LateReadback(LateReadback&&) = delete;
  LateReadback& operator=(LateReadback&&) = delete;

  // The picture queued last time into `out` (`width` x `height` pixels, blue first, top row
  // first; its room kept), and `picture` queued. False if there was none ready.
  [[nodiscard]] bool read(ID3D11Texture2D& picture, std::vector<std::uint32_t>& out, std::uint32_t& width,
                          std::uint32_t& height);

 private:
  struct Slot {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool queued = false;
  };
  [[nodiscard]] bool take(Slot& slot, std::vector<std::uint32_t>& out);

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  std::array<Slot, 2> slots_;
  std::size_t next_ = 0;  // the slot the next copy goes into
};

}  // namespace foc::video
