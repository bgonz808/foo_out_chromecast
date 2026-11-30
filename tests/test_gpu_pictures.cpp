// Pictures handed over on the graphics card (zero copy): a drawing device's picture,
// shared, turned into NV12 on the encoder's device and encoded there - compared with
// the in-memory conversion, pixel by pixel.
#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <vector>

#include "core/video/encode/nv12.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/gpu/gpu_nv12.h"
#include "core/video/gpu/shared_pictures.h"
#include "testing.h"

namespace {

using foc::video::EncodedFrame;
using foc::video::GpuNv12;
using foc::video::SharedPicture;
using foc::video::SharedPictureRing;
using foc::video::VideoEncoder;
using Microsoft::WRL::ComPtr;

constexpr std::uint32_t kWidth = 640;
constexpr std::uint32_t kHeight = 360;

// A device on `card`, as a visualizer would have one.
ComPtr<ID3D11Device> drawing_device(std::uint64_t card) {
  ComPtr<IDXGIFactory1> factory;
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  void** const made = reinterpret_cast<void**>(factory.GetAddressOf());
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (CreateDXGIFactory1(IID_IDXGIFactory1, made) < 0) {
    return nullptr;
  }
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT index = 0; factory->EnumAdapters1(index, adapter.ReleaseAndGetAddressOf()) >= 0; ++index) {
    DXGI_ADAPTER_DESC1 description{};
    if (adapter->GetDesc1(&description) >= 0 && foc::video::card_id(description.AdapterLuid) == card) {
      ComPtr<ID3D11Device> device;
      if (D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                            nullptr, 0, D3D11_SDK_VERSION, device.GetAddressOf(), nullptr, nullptr) >= 0) {
        return device;
      }
    }
  }
  return nullptr;
}

// Blocks of 8 x 8 pixels in strong colours and greys (blue first): the colour of a 2 x 2
// block never straddles two of them, so the two conversions must agree everywhere but
// at the blocks' edges (where the card may filter the colour across them).
std::vector<std::uint32_t> test_picture() {
  constexpr std::array<std::uint32_t, 8> kColours{0x00FF0000U, 0x0000FF00U, 0x000000FFU, 0x00FFFF00U,
                                                  0x0000FFFFU, 0x00FFFFFFU, 0x00000000U, 0x00808080U};
  constexpr std::uint32_t kBlock = 8;
  constexpr std::uint32_t kStep = 3;
  std::vector<std::uint32_t> picture(static_cast<std::size_t>(kWidth) * kHeight);
  for (std::uint32_t row = 0; row < kHeight; ++row) {
    for (std::uint32_t column = 0; column < kWidth; ++column) {
      const std::uint32_t block = (column / kBlock) + ((row / kBlock) * kStep);
      picture.at((static_cast<std::size_t>(row) * kWidth) + column) = kColours.at(block % kColours.size());
    }
  }
  return picture;
}

D3D11_TEXTURE2D_DESC picture_description(DXGI_FORMAT format) {
  D3D11_TEXTURE2D_DESC description{};
  description.Width = kWidth;
  description.Height = kHeight;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = format;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_RENDER_TARGET;
  return description;
}

// The bytes of an NV12 texture of `device`, as nv12.h lays them out.
std::vector<std::byte> read_back(ID3D11Device& device, ID3D11Texture2D& nv12) {
  D3D11_TEXTURE2D_DESC description{};
  nv12.GetDesc(&description);
  description.Usage = D3D11_USAGE_STAGING;
  description.BindFlags = 0;
  description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  description.MiscFlags = 0;
  ComPtr<ID3D11Texture2D> staging;
  ComPtr<ID3D11DeviceContext> context;
  device.GetImmediateContext(context.GetAddressOf());
  if (device.CreateTexture2D(&description, nullptr, staging.GetAddressOf()) < 0) {
    return {};
  }
  context->CopyResource(staging.Get(), &nv12);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped) < 0) {
    return {};
  }
  std::vector<std::byte> bytes(foc::video::nv12_bytes(kWidth, kHeight));
  const auto* source = static_cast<const std::byte*>(mapped.pData);
  // The colour plane follows the brightness plane's `height` rows; rows `RowPitch` apart.
  for (std::uint32_t row = 0; row < kHeight + (kHeight / 2); ++row) {
    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): rows of a mapped texture
    const std::byte* line = source + (static_cast<std::size_t>(row) * mapped.RowPitch);
    // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    std::memcpy(&bytes.at(static_cast<std::size_t>(row) * kWidth), line, kWidth);
  }
  context->Unmap(staging.Get(), 0);
  return bytes;
}

struct Difference {
  int largest = 0;
  double mean = 0.0;
};

Difference differ(const std::vector<std::byte>& one, const std::vector<std::byte>& other, std::size_t from,
                  std::size_t to) {
  Difference result;
  double sum = 0.0;
  for (std::size_t index = from; index < to; ++index) {
    const int gap = std::abs(std::to_integer<int>(one.at(index)) - std::to_integer<int>(other.at(index)));
    result.largest = std::max(result.largest, gap);
    sum += gap;
  }
  result.mean = sum / static_cast<double>(to - from);
  return result;
}

VideoEncoder::Setup encoder_setup() {
  VideoEncoder::Setup setup;
  setup.width = kWidth;
  setup.height = kHeight;
  setup.frames_per_second = 30;
  setup.settings.kbps = 2000;
  setup.settings.effort = 50;
  setup.settings.keyframe_seconds = 2;
  setup.settings.low_latency = true;
  setup.on_gpu = true;
  return setup;
}

// Converts and compares; then encodes ten pictures straight from the card.
void compare_and_encode(VideoEncoder& encoder, ID3D11Device& drawing) {
  const std::vector<std::uint32_t> picture = test_picture();
  const D3D11_TEXTURE2D_DESC description = picture_description(DXGI_FORMAT_B8G8R8A8_UNORM);
  const D3D11_SUBRESOURCE_DATA initial{
      .pSysMem = picture.data(), .SysMemPitch = kWidth * sizeof(std::uint32_t), .SysMemSlicePitch = 0};
  ComPtr<ID3D11Texture2D> source;
  FOC_CHECK(drawing.CreateTexture2D(&description, &initial, source.GetAddressOf()) >= 0);

  SharedPictureRing ring;
  const std::optional<SharedPicture> shared = ring.put(*source.Get());
  FOC_CHECK(shared.has_value());
  FOC_CHECK(ring.card() == encoder.card());
  GpuNv12 converter(*encoder.device(), kWidth, kHeight);
  ID3D11Texture2D* nv12 = shared ? converter.convert(*shared) : nullptr;
  if (nv12 == nullptr) {
    std::cout << "  conversion failed: " << converter.problem() << '\n';
    FOC_CHECK(nv12 != nullptr);
    return;
  }
  const std::vector<std::byte> on_card = read_back(*encoder.device(), *nv12);
  std::vector<std::byte> in_memory(foc::video::nv12_bytes(kWidth, kHeight));
  foc::video::bgra_to_nv12(picture, kWidth, kHeight, in_memory);
  FOC_CHECK(on_card.size() == in_memory.size());
  if (on_card.size() != in_memory.size()) {
    return;
  }
  const std::size_t plane = static_cast<std::size_t>(kWidth) * kHeight;
  const Difference brightness = differ(on_card, in_memory, 0, plane);
  const Difference colour = differ(on_card, in_memory, plane, in_memory.size());
  std::cout << "  card against memory (" << (converter.shaded() ? "shaders" : "video processor")
            << "): brightness largest " << brightness.largest << " mean " << brightness.mean
            << ", colour largest " << colour.largest << " mean " << colour.mean << '\n';
  FOC_CHECK(brightness.largest <= 2);
  FOC_CHECK(colour.mean <= 2.0);
  if (converter.shaded()) {
    // The shaders do nv12.h's arithmetic itself: only rounding apart.
    FOC_CHECK(brightness.largest <= 1);
    FOC_CHECK(colour.largest <= 1);
  }

  // Encoded from the card, ten pictures in a row (the writer never waiting).
  std::vector<EncodedFrame> out;
  constexpr int kPictures = 10;
  for (int number = 0; number < kPictures; ++number) {
    const std::optional<SharedPicture> next = ring.put(*source.Get());
    ID3D11Texture2D* converted = next ? converter.convert(*next) : nullptr;
    FOC_CHECK(converted != nullptr);
    if (converted == nullptr) {
      return;
    }
    FOC_CHECK(encoder.encode(*converted, number == 0, out));
  }
  encoder.finish(out);
  FOC_CHECK(out.size() == static_cast<std::size_t>(kPictures) && out.front().key);
}

FOC_TEST(gpu_pictures_match_the_memory_conversion_and_encode) {
  VideoEncoder encoder;
  const bool started = encoder.start(encoder_setup());
  const std::optional<std::uint64_t> card = encoder.card();
  if (!started || encoder.device() == nullptr || !card) {
    std::cout << "  (no hardware encoder on a graphics card here: skipped)\n";
    return;
  }
  const ComPtr<ID3D11Device> drawing = drawing_device(*card);
  FOC_CHECK(drawing != nullptr);
  if (drawing != nullptr) {
    compare_and_encode(encoder, *drawing.Get());
  }
}

// The writer never waits: with nobody reading, each new picture replaces an unread one.
FOC_TEST(shared_ring_replaces_unread_pictures) {
  VideoEncoder encoder;
  const bool started = encoder.start(encoder_setup());
  const std::optional<std::uint64_t> card = encoder.card();
  if (!started || encoder.device() == nullptr || !card) {
    std::cout << "  (no hardware encoder on a graphics card here: skipped)\n";
    return;
  }
  const ComPtr<ID3D11Device> drawing = drawing_device(*card);
  if (drawing == nullptr) {
    return;
  }
  const D3D11_TEXTURE2D_DESC description = picture_description(DXGI_FORMAT_R8G8B8A8_UNORM);
  ComPtr<ID3D11Texture2D> source;
  FOC_CHECK(drawing->CreateTexture2D(&description, nullptr, source.GetAddressOf()) >= 0);
  SharedPictureRing ring;
  std::optional<SharedPicture> last;
  int handed = 0;
  constexpr int kPuts = 7;
  for (int put = 0; put < kPuts; ++put) {
    last = ring.put(*source.Get());
    handed += last ? 1 : 0;
  }
  FOC_CHECK(handed == kPuts);
  // The newest is read (red first this time); the slots it went round are reused.
  GpuNv12 converter(*encoder.device(), kWidth, kHeight);
  FOC_CHECK(last.has_value() && converter.convert(*last) != nullptr);
  FOC_CHECK(ring.put(*source.Get()).has_value());
}

// A slot drawn into by its taker (as OpenGL would, through the interop): what was put
// there is what is read; a slot given up is free again; the textures stay the same ones.
FOC_TEST(shared_ring_slots_are_drawn_into_directly) {
  VideoEncoder encoder;
  const bool started = encoder.start(encoder_setup());
  const std::optional<std::uint64_t> card = encoder.card();
  if (!started || encoder.device() == nullptr || !card) {
    std::cout << "  (no hardware encoder on a graphics card here: skipped)\n";
    return;
  }
  const ComPtr<ID3D11Device> drawing = drawing_device(*card);
  if (drawing == nullptr) {
    return;
  }
  ComPtr<ID3D11DeviceContext> context;
  drawing->GetImmediateContext(context.GetAddressOf());
  SharedPictureRing ring;
  FOC_CHECK(!ring.begin().has_value());  // (not made yet)
  FOC_CHECK(ring.ready(*drawing.Get(), kWidth, kHeight, DXGI_FORMAT_B8G8R8A8_UNORM));
  FOC_CHECK(ring.card() == card);
  const std::optional<SharedPictureRing::Writing> first = ring.begin();
  FOC_CHECK(first.has_value() && first->texture != nullptr);
  if (!first || first->texture == nullptr) {
    return;
  }
  ring.give_up(first->slot);
  // Once round the ring, the first texture comes again: nothing is remade.
  const ID3D11Texture2D* again = nullptr;
  for (std::size_t round = 0; round < foc::video::kSharedSlots; ++round) {
    FOC_CHECK(ring.ready(*drawing.Get(), kWidth, kHeight, DXGI_FORMAT_B8G8R8A8_UNORM));
    const std::optional<SharedPictureRing::Writing> writing = ring.begin();
    FOC_CHECK(writing.has_value());
    if (!writing) {
      return;
    }
    again = writing->texture;
    ring.give_up(writing->slot);
  }
  FOC_CHECK(again == first->texture);

  const std::vector<std::uint32_t> picture = test_picture();
  const std::optional<SharedPictureRing::Writing> writing = ring.begin();
  FOC_CHECK(writing.has_value());
  if (!writing) {
    return;
  }
  context->UpdateSubresource(writing->texture, 0, nullptr, picture.data(), kWidth * sizeof(std::uint32_t), 0);
  const SharedPicture shared = ring.end(writing->slot);
  GpuNv12 converter(*encoder.device(), kWidth, kHeight);
  ID3D11Texture2D* nv12 = converter.convert(shared);
  FOC_CHECK(nv12 != nullptr);
  if (nv12 == nullptr) {
    return;
  }
  const std::vector<std::byte> on_card = read_back(*encoder.device(), *nv12);
  std::vector<std::byte> in_memory(foc::video::nv12_bytes(kWidth, kHeight));
  foc::video::bgra_to_nv12(picture, kWidth, kHeight, in_memory);
  FOC_CHECK(on_card.size() == in_memory.size());
  if (on_card.size() == in_memory.size()) {
    FOC_CHECK(differ(on_card, in_memory, 0, static_cast<std::size_t>(kWidth) * kHeight).largest <= 2);
  }
}

// The visualizer's picture: a gradient, unlike the layout's blocks.
std::vector<std::uint32_t> visual_picture(std::uint32_t width, std::uint32_t height) {
  constexpr std::uint32_t kFull = 255;
  constexpr std::uint32_t kBlue = 0x40U;
  constexpr std::uint32_t kRedShift = 16;
  constexpr std::uint32_t kGreenShift = 8;
  std::vector<std::uint32_t> picture(static_cast<std::size_t>(width) * height);
  for (std::uint32_t row = 0; row < height; ++row) {
    for (std::uint32_t column = 0; column < width; ++column) {
      picture.at((static_cast<std::size_t>(row) * width) + column) =
          ((column * kFull / width) << kRedShift) | ((row * kFull / height) << kGreenShift) | kBlue;
    }
  }
  return picture;
}

FOC_TEST(gpu_layout_with_the_visualizer_set_in_matches_memory) {
  ComPtr<ID3D11Device> device;
  if (D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                        static_cast<UINT>(D3D11_CREATE_DEVICE_VIDEO_SUPPORT) |
                            static_cast<UINT>(D3D11_CREATE_DEVICE_BGRA_SUPPORT),
                        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr) < 0) {
    std::cout << "  (no graphics card here: skipped)\n";
    return;
  }
  GpuNv12 converter(*device.Get(), kWidth, kHeight);
  if (!converter.shades(DXGI_FORMAT_B8G8R8A8_UNORM)) {
    std::cout << "  (the 3D engine does not convert here: skipped)\n";
    return;
  }
  constexpr std::uint32_t kVisualWidth = 200;
  constexpr std::uint32_t kVisualHeight = 120;
  const std::vector<std::uint32_t> layout = test_picture();
  const std::vector<std::uint32_t> visual = visual_picture(kVisualWidth, kVisualHeight);
  D3D11_TEXTURE2D_DESC description = picture_description(DXGI_FORMAT_B8G8R8A8_UNORM);
  description.BindFlags =
      static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
  const D3D11_SUBRESOURCE_DATA layout_data{
      .pSysMem = layout.data(), .SysMemPitch = kWidth * sizeof(std::uint32_t), .SysMemSlicePitch = 0};
  ComPtr<ID3D11Texture2D> layout_texture;
  FOC_CHECK(device->CreateTexture2D(&description, &layout_data, layout_texture.GetAddressOf()) >= 0);
  description.Width = kVisualWidth;
  description.Height = kVisualHeight;
  const D3D11_SUBRESOURCE_DATA visual_data{
      .pSysMem = visual.data(), .SysMemPitch = kVisualWidth * sizeof(std::uint32_t), .SysMemSlicePitch = 0};
  ComPtr<ID3D11Texture2D> visual_texture;
  FOC_CHECK(device->CreateTexture2D(&description, &visual_data, visual_texture.GetAddressOf()) >= 0);
  if (layout_texture == nullptr || visual_texture == nullptr) {
    return;
  }
  // An even place, and an odd one (colour blocks then take pixels of both).
  constexpr std::array<POINT, 2> kPlaces{POINT{.x = 100, .y = 80}, POINT{.x = 101, .y = 79}};
  // The same picture with red first in memory (as an OpenGL or Direct3D visualizer may
  // hand it over): read as colours, it is the same picture.
  constexpr std::uint32_t kGreenAlpha = 0xFF00FF00U;
  constexpr std::uint32_t kByte = 0xFFU;
  constexpr unsigned kTwoBytes = 16;
  std::vector<std::uint32_t> red_first = visual;
  for (std::uint32_t& pixel : red_first) {
    pixel = (pixel & kGreenAlpha) | ((pixel & kByte) << kTwoBytes) | ((pixel >> kTwoBytes) & kByte);
  }
  description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  const D3D11_SUBRESOURCE_DATA red_first_data{.pSysMem = red_first.data(),
                                              .SysMemPitch = kVisualWidth * sizeof(std::uint32_t),
                                              .SysMemSlicePitch = 0};
  ComPtr<ID3D11Texture2D> red_first_texture;
  FOC_CHECK(device->CreateTexture2D(&description, &red_first_data, red_first_texture.GetAddressOf()) >= 0);
  if (red_first_texture == nullptr) {
    return;
  }
  struct Case {
    POINT place;
    ID3D11Texture2D* visual;
  };
  const std::array<Case, 3> cases{Case{.place = kPlaces.at(0), .visual = visual_texture.Get()},
                                  Case{.place = kPlaces.at(1), .visual = visual_texture.Get()},
                                  Case{.place = kPlaces.at(0), .visual = red_first_texture.Get()}};
  for (const Case& tried : cases) {
    const POINT place = tried.place;
    ID3D11Texture2D* nv12 = converter.convert(*layout_texture.Get(), *tried.visual, place);
    FOC_CHECK(nv12 != nullptr);
    if (nv12 == nullptr) {
      std::cout << "  " << converter.problem() << '\n';
      return;
    }
    const std::vector<std::byte> on_card = read_back(*device.Get(), *nv12);
    std::vector<std::uint32_t> composite = layout;
    for (std::uint32_t row = 0; row < kVisualHeight; ++row) {
      for (std::uint32_t column = 0; column < kVisualWidth; ++column) {
        composite.at((static_cast<std::size_t>(row + static_cast<std::uint32_t>(place.y)) * kWidth) + column +
                     static_cast<std::uint32_t>(place.x)) =
            visual.at((static_cast<std::size_t>(row) * kVisualWidth) + column);
      }
    }
    std::vector<std::byte> in_memory(foc::video::nv12_bytes(kWidth, kHeight));
    foc::video::bgra_to_nv12(composite, kWidth, kHeight, in_memory);
    FOC_CHECK(on_card.size() == in_memory.size());
    if (on_card.size() != in_memory.size()) {
      return;
    }
    const std::size_t plane = static_cast<std::size_t>(kWidth) * kHeight;
    const Difference brightness = differ(on_card, in_memory, 0, plane);
    const Difference colour = differ(on_card, in_memory, plane, in_memory.size());
    std::cout << "  set in at " << place.x << "," << place.y << ": brightness largest " << brightness.largest
              << ", colour largest " << colour.largest << '\n';
    FOC_CHECK(brightness.largest <= 1);
    FOC_CHECK(colour.largest <= 1);
  }
  // A plain conversion after it: the place is cleared again.
  ID3D11Texture2D* plain = converter.convert(*layout_texture.Get());
  FOC_CHECK(plain != nullptr);
  if (plain != nullptr) {
    std::vector<std::byte> in_memory(foc::video::nv12_bytes(kWidth, kHeight));
    foc::video::bgra_to_nv12(layout, kWidth, kHeight, in_memory);
    const std::vector<std::byte> on_card = read_back(*device.Get(), *plain);
    FOC_CHECK(on_card.size() == in_memory.size() &&
              differ(on_card, in_memory, 0, on_card.size()).largest <= 1);
  }
}

}  // namespace
