// Pictures handed over on the graphics card (zero copy): a drawing device's picture,
// shared, turned into NV12 on the encoder's device and encoded there - compared with
// the in-memory conversion, pixel by pixel.
#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <utility>
#include <vector>

#include "core/video/encode/nv12.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/gpu/gpu_nv12.h"
#include "core/video/gpu/shared_pictures.h"
#include "core/video/package/fmp4.h"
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

// 10 bits (an 8b->10b step as the last on the card, for HEVC Main10): the same picture converted to
// P010 - each sample a 16-bit word, the code in its top 10 bits - against BT.709's limited range done at
// 10 bits here (brightness 64 + 876 x luma, colour 512 + 896 x the difference, from each 2 x 2 block's
// average); then encoded, and the stream says 10 bits itself.
std::vector<std::uint16_t> read_back_p010(ID3D11Device& device, ID3D11Texture2D& p010) {
  D3D11_TEXTURE2D_DESC description{};
  p010.GetDesc(&description);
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
  context->CopyResource(staging.Get(), &p010);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped) < 0) {
    return {};
  }
  std::vector<std::uint16_t> words(foc::video::nv12_bytes(kWidth, kHeight));
  const auto* source = static_cast<const std::byte*>(mapped.pData);
  for (std::uint32_t row = 0; row < kHeight + (kHeight / 2); ++row) {
    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): rows of a mapped texture
    const std::byte* line = source + (static_cast<std::size_t>(row) * mapped.RowPitch);
    // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    std::memcpy(&words.at(static_cast<std::size_t>(row) * kWidth), line, kWidth * sizeof(std::uint16_t));
  }
  context->Unmap(staging.Get(), 0);
  return words;
}

// The 10-bit codes of `picture` (blue first), as P010 holds them less the shift: brightness, then
// colour pairs (blue difference, red difference).
std::vector<int> ten_bit_reference(const std::vector<std::uint32_t>& picture) {
  constexpr double kRed = 0.2126;
  constexpr double kGreen = 0.7152;
  constexpr double kBlue = 0.0722;
  const auto channels = [&](std::uint32_t column, std::uint32_t row) {
    const std::uint32_t pixel = picture.at((static_cast<std::size_t>(row) * kWidth) + column);
    return std::array<double, 3>{((pixel >> 16U) & 0xFFU) / 255.0, ((pixel >> 8U) & 0xFFU) / 255.0,
                                 (pixel & 0xFFU) / 255.0};
  };
  std::vector<int> codes;
  codes.reserve(foc::video::nv12_bytes(kWidth, kHeight));
  for (std::uint32_t row = 0; row < kHeight; ++row) {
    for (std::uint32_t column = 0; column < kWidth; ++column) {
      const auto [red, green, blue] = channels(column, row);
      codes.push_back(
          static_cast<int>(std::lround(64.0 + (876.0 * ((kRed * red) + (kGreen * green) + (kBlue * blue))))));
    }
  }
  for (std::uint32_t row = 0; row < kHeight; row += 2) {
    for (std::uint32_t column = 0; column < kWidth; column += 2) {
      std::array<double, 3> sum{};
      for (const auto [dx, dy] :
           {std::pair{0U, 0U}, std::pair{1U, 0U}, std::pair{0U, 1U}, std::pair{1U, 1U}}) {
        const std::array<double, 3> one = channels(column + dx, row + dy);
        for (std::size_t at = 0; at < 3; ++at) {
          sum.at(at) += one.at(at) / 4.0;
        }
      }
      const double luma = (kRed * sum[0]) + (kGreen * sum[1]) + (kBlue * sum[2]);
      codes.push_back(static_cast<int>(std::lround(512.0 + (896.0 * (sum[2] - luma) / 1.8556))));
      codes.push_back(static_cast<int>(std::lround(512.0 + (896.0 * (sum[0] - luma) / 1.5748))));
    }
  }
  return codes;
}

FOC_TEST(gpu_pictures_at_ten_bits_are_p010_and_encode_as_main10) {
  VideoEncoder::Setup setup = encoder_setup();
  setup.codec = foc::video::Codec::Hevc;
  setup.depth = foc::video::Depth::Ten;
  VideoEncoder encoder;
  const bool started = encoder.start(setup);
  if (!started || encoder.device() == nullptr || !encoder.card()) {
    std::cout << "  (no hardware HEVC Main10 encoder on a graphics card here: skipped - " << encoder.problem()
              << ")\n";
    return;
  }
  const std::vector<std::uint32_t> picture = test_picture();
  D3D11_TEXTURE2D_DESC description = picture_description(DXGI_FORMAT_B8G8R8A8_UNORM);
  description.BindFlags =
      static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
  const D3D11_SUBRESOURCE_DATA initial{
      .pSysMem = picture.data(), .SysMemPitch = kWidth * sizeof(std::uint32_t), .SysMemSlicePitch = 0};
  ComPtr<ID3D11Texture2D> source;
  FOC_CHECK(encoder.device()->CreateTexture2D(&description, &initial, source.GetAddressOf()) >= 0);
  if (source == nullptr) {
    return;
  }
  GpuNv12 converter(*encoder.device(), kWidth, kHeight, foc::video::Depth::Ten);
  ID3D11Texture2D* p010 = converter.convert(*source.Get());
  if (p010 == nullptr) {
    std::cout << "  conversion failed: " << converter.problem() << '\n';
    FOC_CHECK(p010 != nullptr);
    return;
  }
  D3D11_TEXTURE2D_DESC made{};
  p010->GetDesc(&made);
  FOC_CHECK(made.Format == DXGI_FORMAT_P010);
  const std::vector<std::uint16_t> words = read_back_p010(*encoder.device(), *p010);
  const std::vector<int> reference = ten_bit_reference(picture);
  FOC_CHECK(words.size() == reference.size());
  if (words.size() != reference.size()) {
    return;
  }
  constexpr unsigned kShift = 6;
  constexpr std::uint16_t kBelow = (1U << kShift) - 1U;
  const std::size_t plane = static_cast<std::size_t>(kWidth) * kHeight;
  bool layout = true;
  int brightness = 0;
  double colour_sum = 0.0;
  for (std::size_t at = 0; at < words.size(); ++at) {
    layout = layout && (words.at(at) & kBelow) == 0;
    const int gap = std::abs((words.at(at) >> kShift) - reference.at(at));
    if (at < plane) {
      brightness = std::max(brightness, gap);
    } else {
      colour_sum += gap;
    }
  }
  const double colour_mean = colour_sum / static_cast<double>(words.size() - plane);
  std::cout << "  10-bit on the card (" << (converter.shaded() ? "shaders" : "video processor")
            << ") against BT.709 at 10 bits: brightness largest " << brightness << ", colour mean "
            << colour_mean << '\n';
  FOC_CHECK(layout);  // the code in the top 10 bits
  // (The shaders do this arithmetic: rounding apart. A video processor: as the 8-bit test allows, x4.)
  FOC_CHECK(brightness <= (converter.shaded() ? 1 : 8));
  FOC_CHECK(colour_mean <= (converter.shaded() ? 1.0 : 8.0));

  std::vector<EncodedFrame> out;
  constexpr int kPictures = 10;
  for (int number = 0; number < kPictures; ++number) {
    ID3D11Texture2D* converted = converter.convert(*source.Get());
    FOC_CHECK(converted != nullptr);
    if (converted == nullptr) {
      return;
    }
    FOC_CHECK(encoder.encode(*converted, number == 0, out));
  }
  encoder.finish(out);
  FOC_CHECK(out.size() == static_cast<std::size_t>(kPictures) && out.front().key);
  foc::video::VideoParameters parameters;
  for (const EncodedFrame& frame : out) {
    foc::video::find_parameters(foc::video::Codec::Hevc, frame.bytes.view(), parameters);
  }
  const std::optional<foc::video::SequenceFormat> format =
      foc::video::hevc_sequence_format(parameters.sequence);
  FOC_CHECK(format.has_value() && format->luma_bits == 10 && format->chroma_bits == 10);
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
    ID3D11Texture2D* nv12 = converter.convert(*layout_texture.Get(), *tried.visual, place,
                                              SIZE{.cx = kVisualWidth, .cy = kVisualHeight});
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

// The layout as a layer over the visualizer's picture, which is the whole picture: each pixel the
// layer's (premultiplied) over the visualizer's by how much the layer covers - none of it, half, all.
FOC_TEST(gpu_a_layer_over_the_visualizer_matches_memory) {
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
  constexpr std::uint32_t kByte = 0xFFU;
  constexpr std::uint32_t kHalf = 0x80U;
  constexpr unsigned kBits = 8;
  constexpr unsigned kAlphaShift = 24;
  constexpr std::uint32_t kBands = 3;
  const std::vector<std::uint32_t> visual = test_picture();
  // Three bands down the picture: nothing, a half-covering wash, an opaque picture.
  const std::vector<std::uint32_t> opaque = visual_picture(kWidth, kHeight);
  std::vector<std::uint32_t> layer(static_cast<std::size_t>(kWidth) * kHeight);
  std::vector<std::uint32_t> composite(layer.size());
  for (std::uint32_t row = 0; row < kHeight; ++row) {
    const std::uint32_t alpha =
        std::array<std::uint32_t, kBands>{0U, kHalf, kByte}.at(row * kBands / kHeight);
    for (std::uint32_t column = 0; column < kWidth; ++column) {
      const std::size_t at = (static_cast<std::size_t>(row) * kWidth) + column;
      std::uint32_t over = alpha << kAlphaShift;
      std::uint32_t seen = kByte << kAlphaShift;
      for (unsigned shift = 0; shift < 3 * kBits; shift += kBits) {
        // (Premultiplied: a channel never over its alpha.)
        const std::uint32_t channel = ((opaque.at(at) >> shift) & kByte) * alpha / kByte;
        const std::uint32_t under = (visual.at(at) >> shift) & kByte;
        over |= channel << shift;
        seen |= std::min(kByte, channel + (((under * (kByte - alpha)) + (kByte / 2)) / kByte)) << shift;
      }
      layer.at(at) = over;
      composite.at(at) = seen;
    }
  }
  D3D11_TEXTURE2D_DESC description = picture_description(DXGI_FORMAT_B8G8R8A8_UNORM);
  description.BindFlags =
      static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
  const D3D11_SUBRESOURCE_DATA layer_data{
      .pSysMem = layer.data(), .SysMemPitch = kWidth * sizeof(std::uint32_t), .SysMemSlicePitch = 0};
  const D3D11_SUBRESOURCE_DATA visual_data{
      .pSysMem = visual.data(), .SysMemPitch = kWidth * sizeof(std::uint32_t), .SysMemSlicePitch = 0};
  ComPtr<ID3D11Texture2D> layer_texture;
  ComPtr<ID3D11Texture2D> visual_texture;
  FOC_CHECK(device->CreateTexture2D(&description, &layer_data, layer_texture.GetAddressOf()) >= 0);
  FOC_CHECK(device->CreateTexture2D(&description, &visual_data, visual_texture.GetAddressOf()) >= 0);
  if (layer_texture == nullptr || visual_texture == nullptr) {
    return;
  }
  ID3D11Texture2D* nv12 = converter.convert_under(*layer_texture.Get(), *visual_texture.Get());
  FOC_CHECK(nv12 != nullptr);
  if (nv12 == nullptr) {
    std::cout << "  " << converter.problem() << '\n';
    return;
  }
  const std::vector<std::byte> on_card = read_back(*device.Get(), *nv12);
  std::vector<std::byte> in_memory(foc::video::nv12_bytes(kWidth, kHeight));
  foc::video::bgra_to_nv12(composite, kWidth, kHeight, in_memory);
  FOC_CHECK(on_card.size() == in_memory.size());
  if (on_card.size() != in_memory.size()) {
    return;
  }
  const std::size_t plane = static_cast<std::size_t>(kWidth) * kHeight;
  const Difference brightness = differ(on_card, in_memory, 0, plane);
  const Difference colour = differ(on_card, in_memory, plane, in_memory.size());
  std::cout << "  a layer over the whole picture: brightness largest " << brightness.largest
            << ", colour largest " << colour.largest << '\n';
  FOC_CHECK(brightness.largest <= 1);
  FOC_CHECK(colour.largest <= 1);
  // A plain conversion after it reads the layer alone again.
  ID3D11Texture2D* plain = converter.convert(*visual_texture.Get());
  FOC_CHECK(plain != nullptr);
  if (plain != nullptr) {
    std::vector<std::byte> expected(foc::video::nv12_bytes(kWidth, kHeight));
    foc::video::bgra_to_nv12(visual, kWidth, kHeight, expected);
    const std::vector<std::byte> converted = read_back(*device.Get(), *plain);
    FOC_CHECK(converted.size() == expected.size() &&
              differ(converted, expected, 0, converted.size()).largest <= 1);
  }
}

// The brightness of the NV12 picture `nv12` (the test's size) at (column, row).
int luma_at(const std::vector<std::byte>& nv12, std::uint32_t column, std::uint32_t row) {
  return static_cast<int>(nv12.at((static_cast<std::size_t>(row) * kWidth) + column));
}

// Along `row` across `area`: never falling by more than one.
bool rises_along(const std::vector<std::byte>& nv12, std::uint32_t row, const RECT& area) {
  for (std::uint32_t column = static_cast<std::uint32_t>(area.left) + 1U; std::cmp_less(column, area.right);
       ++column) {
    if (luma_at(nv12, column, row) + 1 < luma_at(nv12, column - 1, row)) {
      return false;
    }
  }
  return true;
}

// A third of the way across `area`: every row within one of the middle one.
bool rows_alike(const std::vector<std::byte>& nv12, const RECT& area) {
  const auto column = static_cast<std::uint32_t>(area.left + ((area.right - area.left) / 3));
  const auto middle = static_cast<std::uint32_t>((area.top + area.bottom) / 2);
  for (auto row = static_cast<std::uint32_t>(area.top); std::cmp_less(row, area.bottom); ++row) {
    if (std::abs(luma_at(nv12, column, row) - luma_at(nv12, column, middle)) > 1) {
      return false;
    }
  }
  return true;
}

// Brightness values outside `area` more than one away from `expected`'s.
std::size_t moved_outside(const std::vector<std::byte>& nv12, const std::vector<std::byte>& expected,
                          const RECT& area) {
  std::size_t moved = 0;
  for (std::uint32_t row = 0; row < kHeight; ++row) {
    for (std::uint32_t column = 0; column < kWidth; ++column) {
      const POINT at{.x = static_cast<LONG>(column), .y = static_cast<LONG>(row)};
      const std::size_t index = (static_cast<std::size_t>(row) * kWidth) + column;
      if (PtInRect(&area, at) == FALSE &&
          std::abs(static_cast<int>(nv12.at(index)) - static_cast<int>(expected.at(index))) > 1) {
        ++moved;
      }
    }
  }
  return moved;
}

// Drawn at half its place each way (draw_scale.h) and scaled up into it: a ramp stays a ramp
// from end to end, alike in every row, and nothing outside the place moves.
FOC_TEST(gpu_a_visualizer_drawn_smaller_is_scaled_up_into_its_place) {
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
  constexpr std::array<POINT, 1> kPlaces{POINT{.x = 100, .y = 80}};
  const std::vector<std::uint32_t> layout = test_picture();
  D3D11_TEXTURE2D_DESC description = picture_description(DXGI_FORMAT_B8G8R8A8_UNORM);
  description.BindFlags =
      static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
  const D3D11_SUBRESOURCE_DATA layout_data{
      .pSysMem = layout.data(), .SysMemPitch = kWidth * sizeof(std::uint32_t), .SysMemSlicePitch = 0};
  ComPtr<ID3D11Texture2D> layout_texture;
  FOC_CHECK(device->CreateTexture2D(&description, &layout_data, layout_texture.GetAddressOf()) >= 0);
  if (layout_texture == nullptr) {
    return;
  }
  constexpr std::uint32_t kHalfWidth = kVisualWidth / 2;
  constexpr std::uint32_t kHalfHeight = kVisualHeight / 2;
  constexpr std::uint32_t kRampMost = 255;
  constexpr std::uint32_t kOpaque = 0xFF000000U;
  constexpr std::uint32_t kGreyStep = 0x010101U;
  std::vector<std::uint32_t> ramp(static_cast<std::size_t>(kHalfWidth) * kHalfHeight);
  for (std::uint32_t row = 0; row < kHalfHeight; ++row) {
    for (std::uint32_t column = 0; column < kHalfWidth; ++column) {
      ramp.at((static_cast<std::size_t>(row) * kHalfWidth) + column) =
          kOpaque | (kGreyStep * (column * kRampMost / (kHalfWidth - 1)));
    }
  }
  D3D11_TEXTURE2D_DESC halved = description;
  halved.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  halved.Width = kHalfWidth;
  halved.Height = kHalfHeight;
  const D3D11_SUBRESOURCE_DATA ramp_data{
      .pSysMem = ramp.data(), .SysMemPitch = kHalfWidth * sizeof(std::uint32_t), .SysMemSlicePitch = 0};
  ComPtr<ID3D11Texture2D> ramp_texture;
  FOC_CHECK(device->CreateTexture2D(&halved, &ramp_data, ramp_texture.GetAddressOf()) >= 0);
  const POINT place = kPlaces.at(0);
  ID3D11Texture2D* scaled = ramp_texture != nullptr
                                ? converter.convert(*layout_texture.Get(), *ramp_texture.Get(), place,
                                                    SIZE{.cx = kVisualWidth, .cy = kVisualHeight})
                                : nullptr;
  FOC_CHECK(scaled != nullptr);
  if (scaled == nullptr) {
    return;
  }
  const std::vector<std::byte> on_card = read_back(*device.Get(), *scaled);
  std::vector<std::byte> layout_only(foc::video::nv12_bytes(kWidth, kHeight));
  foc::video::bgra_to_nv12(layout, kWidth, kHeight, layout_only);
  const RECT area{.left = place.x,
                  .top = place.y,
                  .right = place.x + static_cast<LONG>(kVisualWidth),
                  .bottom = place.y + static_cast<LONG>(kVisualHeight)};
  const std::uint32_t middle = static_cast<std::uint32_t>(place.y) + (kVisualHeight / 2);
  // Along the middle row: rising (Catmull-Rom may overshoot a step; a ramp has none),
  // black-ish at the left end and white-ish at the right (limited range: 16-235).
  constexpr int kBlackLuma = 16;
  constexpr int kWhiteLuma = 235;
  constexpr int kNear = 3;
  FOC_CHECK(rises_along(on_card, middle, area));
  FOC_CHECK(std::abs(luma_at(on_card, static_cast<std::uint32_t>(area.left), middle) - kBlackLuma) <= kNear);
  FOC_CHECK(std::abs(luma_at(on_card, static_cast<std::uint32_t>(area.right) - 1, middle) - kWhiteLuma) <=
            kNear);
  FOC_CHECK(rows_alike(on_card, area));
  FOC_CHECK(moved_outside(on_card, layout_only, area) == 0);
}
}  // namespace
