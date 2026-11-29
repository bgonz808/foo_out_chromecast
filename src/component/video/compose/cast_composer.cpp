#include "cast_composer.h"

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <d2d1helper.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

namespace foc {

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kFree = 0;  // shared_pictures.h's keys
constexpr UINT kFilled = 1;
constexpr DWORD kWriterWaitMs = 4;
constexpr float kPlainDpi = 96.0F;
// ID2D1Factory1's identifier. Its header offers it only through a compiler extension.
constexpr GUID kFactory1Id = {0xbb12d362, 0xdaee, 0x4b9a, {0xaa, 0x1d, 0x14, 0xba, 0x40, 0x1c, 0xfa, 0x1f}};

}  // namespace

SIZE CastComposer::visualiser_size(std::uint32_t width, std::uint32_t height) {
  static_cast<void>(width);  // 16:9: the height says the scale
  const float scale = static_cast<float>(height) / layout::kCanvasHeight;
  const D2D1_RECT_F area = layout::kVisualiserArea;
  return SIZE{.cx = std::lround((area.right - area.left) * scale),
              .cy = std::lround((area.bottom - area.top) * scale)};
}

CastComposer::CastComposer(ID3D11Device& device, std::uint32_t width, std::uint32_t height)
    : device_(&device), scale_(static_cast<float>(height) / layout::kCanvasHeight) {
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<ID2D1Device> drawing;
  const D2D1_FACTORY_OPTIONS options{.debugLevel = D2D1_DEBUG_LEVEL_NONE};
  // Shared with the encoder's own threads: Direct2D locks around its use of the device.
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  void** const made = reinterpret_cast<void**>(factory_.GetAddressOf());
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, kFactory1Id, &options, made) < 0 ||
      device_.As(&dxgi) < 0 || factory_->CreateDevice(dxgi.Get(), &drawing) < 0 ||
      drawing->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context_) < 0) {
    (void)fail("Direct2D could not be started on the encoder's graphics card.");
    return;
  }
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
  ComPtr<IDXGISurface> surface;
  const D2D1_BITMAP_PROPERTIES1 as_target{
      .pixelFormat = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
      .dpiX = kPlainDpi,
      .dpiY = kPlainDpi,
      .bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
      .colorContext = nullptr};
  if (device.CreateTexture2D(&description, nullptr, output_.GetAddressOf()) < 0 || output_.As(&surface) < 0 ||
      context_->CreateBitmapFromDxgiSurface(surface.Get(), &as_target, &target_) < 0) {
    target_.Reset();
    (void)fail("The cast picture could not be made on the encoder's graphics card.");
    return;
  }
  context_->SetTarget(target_.Get());
  context_->SetDpi(kPlainDpi, kPlainDpi);
  if (!painter_.prepare_text()) {
    target_.Reset();
    (void)fail("The cast picture's text could not be set up.");
  }
}

bool CastComposer::fail(std::string why) {
  problem_ = std::move(why);
  return false;
}

void CastComposer::set_cover(const layout::CoverPixels& cover) {
  if (context_ != nullptr) {
    painter_.set_cover(*context_.Get(), cover);
  }
}

ID2D1Bitmap1* CastComposer::shared_bitmap(const video::SharedPicture& picture, IDXGIKeyedMutex*& lock) {
  if (picture.ring != ring_) {
    opened_ = {};
    ring_ = picture.ring;
  }
  Opened& opened = opened_.at(picture.slot);
  if (opened.bitmap == nullptr) {
    ComPtr<ID3D11Device1> device;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<IDXGISurface> surface;
    const D2D1_BITMAP_PROPERTIES1 properties{
        .pixelFormat = D2D1::PixelFormat(ring_->format, D2D1_ALPHA_MODE_IGNORE),
        .dpiX = kPlainDpi,
        .dpiY = kPlainDpi,
        .bitmapOptions = D2D1_BITMAP_OPTIONS_NONE,
        .colorContext = nullptr};
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
    void** const out = reinterpret_cast<void**>(texture.GetAddressOf());
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    if (device_.As(&device) < 0 ||
        device->OpenSharedResource1(ring_->handles.at(picture.slot), IID_ID3D11Texture2D, out) < 0 ||
        texture.As(&opened.lock) < 0 || texture.As(&surface) < 0 ||
        context_->CreateBitmapFromDxgiSurface(surface.Get(), &properties, &opened.bitmap) < 0) {
      opened = {};
      (void)fail("The visualizer's picture could not be opened on the encoder's graphics card.");
      return nullptr;
    }
  }
  lock = opened.lock.Get();
  return opened.bitmap.Get();
}

ID2D1Bitmap1* CastComposer::uploaded_bitmap(const HostedFrame& picture) {
  constexpr UINT32 kBytesPerPixel = 4;
  const D2D1_SIZE_U size =
      D2D1::SizeU(static_cast<UINT32>(picture.width), static_cast<UINT32>(picture.height));
  if (uploaded_ != nullptr) {
    const D2D1_SIZE_U held = uploaded_->GetPixelSize();
    if (held.width != size.width || held.height != size.height) {
      uploaded_.Reset();
    }
  }
  if (uploaded_ == nullptr) {
    const D2D1_BITMAP_PROPERTIES1 properties{
        .pixelFormat = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        .dpiX = kPlainDpi,
        .dpiY = kPlainDpi,
        .bitmapOptions = D2D1_BITMAP_OPTIONS_NONE,
        .colorContext = nullptr};
    if (context_->CreateBitmap(size, nullptr, 0, &properties, &uploaded_) < 0) {
      (void)fail("The visualizer's picture could not be put on the encoder's graphics card.");
      return nullptr;
    }
    uploaded_number_ = 0;
  }
  if (uploaded_number_ != picture.number &&
      picture.pixels.size() >= static_cast<std::size_t>(size.width) * size.height) {
    (void)uploaded_->CopyFromMemory(nullptr, picture.pixels.data(), size.width * kBytesPerPixel);
    uploaded_number_ = picture.number;
  }
  return uploaded_.Get();
}

ID3D11Texture2D* CastComposer::compose(const layout::NowPlaying& now, const HostedFrame& picture) {
  if (!ready()) {
    return nullptr;
  }
  IDXGIKeyedMutex* lock = nullptr;
  ID2D1Bitmap1* visual = nullptr;
  if (picture.shared) {
    visual = shared_bitmap(*picture.shared, lock);
    if (lock != nullptr && lock->AcquireSync(kFilled, kWriterWaitMs) != S_OK) {
      visual = nullptr;  // being replaced just then: the place is left as it was drawn last
      lock = nullptr;
    }
  } else if (picture.number != 0) {
    visual = uploaded_bitmap(picture);
  }
  context_->BeginDraw();
  context_->SetTransform(D2D1::Matrix3x2F::Scale(scale_, scale_));
  painter_.paint(
      *context_.Get(), now,
      [this, visual](D2D1_RECT_F area) {
        if (visual != nullptr) {
          context_->DrawBitmap(visual, area, 1.0F, D2D1_INTERPOLATION_MODE_LINEAR, nullptr);
        }
      },
      true);
  const HRESULT drawn = context_->EndDraw();
  if (lock != nullptr) {
    lock->ReleaseSync(kFree);
  }
  if (drawn < 0) {
    (void)fail("The cast picture could not be drawn.");
    return nullptr;
  }
  return output_.Get();
}

}  // namespace foc
