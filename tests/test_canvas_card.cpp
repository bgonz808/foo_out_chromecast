// A GDI visualizer's canvas mirrored on the card (core/video/gpu/canvas_card.h): what is
// handed over is the canvas, pixel for pixel - scrolled sideways (rolled, nothing moved),
// painted across the roll's seam, scrolled some other way after a roll - read back from
// the shared texture.
#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <optional>
#include <span>
#include <vector>

#include "core/attributes.h"
#include "core/video/gpu/canvas_card.h"
#include "core/video/gpu/shared_pictures.h"
#include "testing.h"

namespace {

using foc::CanvasCard;
using foc::video::SharedPicture;
using Microsoft::WRL::ComPtr;

constexpr int kWidth = 256;
constexpr int kHeight = 48;

ComPtr<ID3D11Device> card_device() {
  ComPtr<ID3D11Device> device;
  if (D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr,
                        0, D3D11_SDK_VERSION, device.GetAddressOf(), nullptr, nullptr) < 0) {
    return nullptr;
  }
  return device;
}

// A canvas in memory, as copy_graphics.cpp keeps one: 32-bit pixels, top row first.
struct Canvas {
  std::vector<std::uint32_t> pixels = std::vector<std::uint32_t>(static_cast<std::size_t>(kWidth) * kHeight);
  std::uint32_t next = 1;

  std::uint32_t& at(int column, int row) FOC_LIFETIMEBOUND {
    return pixels.at((static_cast<std::size_t>(row) * kWidth) + static_cast<std::size_t>(column));
  }
  [[nodiscard]] const std::byte* bits() const { return std::as_bytes(std::span(pixels)).data(); }
  // Painted: every pixel of the columns a new value.
  RECT paint(int left, int right) {
    for (int row = 0; row < kHeight; ++row) {
      for (int column = left; column < right; ++column) {
        at(column, row) = 0xFF000000U | (next++ & 0xFFFFFFU);
      }
    }
    return RECT{.left = left, .top = 0, .right = right, .bottom = kHeight};
  }
  // Scrolled by dx (negative: to the left) within columns [left, right), as ScrollWindowEx
  // moves pixels; what is left behind is painted after.
  void scroll(int left, int right, int dx) {
    const std::vector<std::uint32_t> was = pixels;
    for (int row = 0; row < kHeight; ++row) {
      for (int column = left; column < right; ++column) {
        const int from = column - dx;
        if (from >= left && from < right) {
          at(column, row) = was.at((static_cast<std::size_t>(row) * kWidth) + static_cast<std::size_t>(from));
        }
      }
    }
  }
};

// The picture handed over, read back from its shared texture.
std::vector<std::uint32_t> read_back(ID3D11Device& device, const SharedPicture& picture) {
  const ComPtr<ID3D11Texture2D> slot = foc::video::texture_on(device, *picture.ring, picture.slot);
  ComPtr<IDXGIKeyedMutex> lock;
  if (slot == nullptr || slot.As(&lock) < 0 || lock->AcquireSync(1, INFINITE) != S_OK) {
    return {};
  }
  D3D11_TEXTURE2D_DESC description{};
  slot->GetDesc(&description);
  description.Usage = D3D11_USAGE_STAGING;
  description.BindFlags = 0;
  description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  description.MiscFlags = 0;
  ComPtr<ID3D11Texture2D> staging;
  ComPtr<ID3D11DeviceContext> context;
  device.GetImmediateContext(context.GetAddressOf());
  std::vector<std::uint32_t> out;
  if (device.CreateTexture2D(&description, nullptr, staging.GetAddressOf()) >= 0) {
    context->CopyResource(staging.Get(), slot.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped) >= 0) {
      const std::span<const std::byte> rows(static_cast<const std::byte*>(mapped.pData),
                                            static_cast<std::size_t>(mapped.RowPitch) * kHeight);
      out.resize(static_cast<std::size_t>(kWidth) * kHeight);
      for (int row = 0; row < kHeight; ++row) {
        const std::span<const std::byte> line = rows.subspan(static_cast<std::size_t>(row) * mapped.RowPitch,
                                                             static_cast<std::size_t>(kWidth) * 4);
        std::memcpy(&out.at(static_cast<std::size_t>(row) * kWidth), line.data(), line.size());
      }
      context->Unmap(staging.Get(), 0);
    }
  }
  lock->ReleaseSync(0);
  return out;
}

// Handed over and read back: the canvas as it is now?
bool matches(CanvasCard& card, ID3D11Device& device, const Canvas& canvas) {
  const std::optional<SharedPicture> picture = card.put(device, canvas.bits(), kWidth, kHeight);
  return picture.has_value() && read_back(device, *picture) == canvas.pixels;
}

FOC_TEST(canvas_card_rolls_a_sideways_scroll) {
  const ComPtr<ID3D11Device> device = card_device();
  if (device == nullptr) {
    std::cout << "  (no graphics card here: skipped)\n";
    return;
  }
  CanvasCard card;
  Canvas canvas;
  (void)canvas.paint(0, kWidth);
  FOC_CHECK(matches(card, *device.Get(), canvas));  // the first: whole
  const RECT all{.left = 0, .top = 0, .right = kWidth, .bottom = kHeight};
  // A spectrogram: everything 7 to the left, the newest 7 columns painted at the right
  // edge. 7 does not divide 256: the roll comes round past the start, and the new
  // columns then lie across the mirror's seam (in two pieces).
  constexpr int kStep = 7;
  bool all_matched = true;
  for (int frame = 0; frame < 45; ++frame) {
    canvas.scroll(0, kWidth, -kStep);
    card.scrolled(all, all, -kStep, 0);
    card.painted(canvas.paint(kWidth - kStep, kWidth));
    all_matched = matches(card, *device.Get(), canvas) && all_matched;
  }
  FOC_CHECK(all_matched);
  const CanvasCard::Figures rolled = card.take_figures();
  FOC_CHECK(rolled.rolls == 45 && rolled.moves == 0 && rolled.whole == 1);
  FOC_CHECK(rolled.bytes == (static_cast<std::uint64_t>(kWidth) * kHeight * 4) +
                                (45ULL * kStep * kHeight * 4));  // the strips only, after the first

  // Another scroll after a roll (half the canvas): everything once more, unrolled - and
  // a sideways scroll after that rolls again.
  const RECT left{.left = 0, .top = 0, .right = kWidth / 2, .bottom = kHeight};
  canvas.scroll(0, kWidth / 2, -3);
  card.scrolled(left, left, -3, 0);
  card.painted(canvas.paint((kWidth / 2) - 3, kWidth / 2));
  FOC_CHECK(matches(card, *device.Get(), canvas));
  canvas.scroll(0, kWidth, -kStep);
  card.scrolled(all, all, -kStep, 0);
  card.painted(canvas.paint(kWidth - kStep, kWidth));
  FOC_CHECK(matches(card, *device.Get(), canvas));
  const CanvasCard::Figures after = card.take_figures();
  FOC_CHECK(after.whole == 1 && after.whole_unrolled == 1 && after.rolls == 1);
}

// Any other scroll - a part of the window, up and down - moved on the card by way of the
// scratch (never a copy of the mirror onto itself); and, with rolling off, the whole
// window's sideways scrolls the same way. The canvas each time, pixel for pixel.
FOC_TEST(canvas_card_moves_other_scrolls_by_its_scratch) {
  const ComPtr<ID3D11Device> device = card_device();
  if (device == nullptr) {
    std::cout << "  (no graphics card here: skipped)\n";
    return;
  }
  CanvasCard card;
  Canvas canvas;
  (void)canvas.paint(0, kWidth);
  FOC_CHECK(matches(card, *device.Get(), canvas));
  const RECT left{.left = 0, .top = 0, .right = kWidth / 2, .bottom = kHeight};
  bool all_matched = true;
  for (int frame = 0; frame < 20; ++frame) {
    canvas.scroll(0, kWidth / 2, -5);
    card.scrolled(left, left, -5, 0);
    card.painted(canvas.paint((kWidth / 2) - 5, kWidth / 2));
    all_matched = matches(card, *device.Get(), canvas) && all_matched;
  }
  FOC_CHECK(all_matched);
  const CanvasCard::Figures part = card.take_figures();
  FOC_CHECK(part.moves == 20 && part.moves_onto_itself == 0 && part.rolls == 0 && part.whole == 1);

  CanvasCard::set_rolling(false);
  const RECT all{.left = 0, .top = 0, .right = kWidth, .bottom = kHeight};
  for (int frame = 0; frame < 20; ++frame) {
    canvas.scroll(0, kWidth, -7);
    card.scrolled(all, all, -7, 0);
    card.painted(canvas.paint(kWidth - 7, kWidth));
    all_matched = matches(card, *device.Get(), canvas) && all_matched;
  }
  CanvasCard::set_rolling(true);
  FOC_CHECK(all_matched);
  const CanvasCard::Figures moved = card.take_figures();
  FOC_CHECK(moved.moves == 20 && moved.rolls == 0 && moved.whole == 0);
}

// The ring's own part: a picture put rolled is the source with its columns put straight.
FOC_TEST(shared_ring_puts_a_rolled_picture_straight) {
  const ComPtr<ID3D11Device> device = card_device();
  if (device == nullptr) {
    std::cout << "  (no graphics card here: skipped)\n";
    return;
  }
  std::vector<std::uint32_t> source(static_cast<std::size_t>(kWidth) * kHeight);
  for (std::size_t index = 0; index < source.size(); ++index) {
    source.at(index) = 0xFF000000U | static_cast<std::uint32_t>(index);
  }
  D3D11_TEXTURE2D_DESC description{};
  description.Width = kWidth;
  description.Height = kHeight;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  const D3D11_SUBRESOURCE_DATA data{
      .pSysMem = source.data(), .SysMemPitch = kWidth * 4, .SysMemSlicePitch = 0};
  ComPtr<ID3D11Texture2D> texture;
  FOC_CHECK(device->CreateTexture2D(&description, &data, texture.GetAddressOf()) >= 0);
  foc::video::SharedPictureRing ring;
  constexpr UINT kRoll = 100;
  const std::optional<SharedPicture> picture = ring.put(*texture.Get(), kRoll);
  FOC_CHECK(picture.has_value());
  if (!picture) {
    return;
  }
  const std::vector<std::uint32_t> back = read_back(*device.Get(), *picture);
  bool straight = back.size() == source.size();
  for (int row = 0; straight && row < kHeight; ++row) {
    for (int column = 0; column < kWidth; ++column) {
      const int from = (column + static_cast<int>(kRoll)) % kWidth;
      straight = straight &&
                 back.at((static_cast<std::size_t>(row) * kWidth) + static_cast<std::size_t>(column)) ==
                     source.at((static_cast<std::size_t>(row) * kWidth) + static_cast<std::size_t>(from));
    }
  }
  FOC_CHECK(straight);
}

}  // namespace
