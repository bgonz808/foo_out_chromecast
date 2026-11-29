#include "cast_composer.h"

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <d2d1helper.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>

#include "component/video/layout_colours.h"

namespace foc {

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kFree = 0;  // shared_pictures.h's keys
constexpr UINT kFilled = 1;
constexpr DWORD kNoWait = 0;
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

POINT CastComposer::visualiser_origin() const noexcept {
  return POINT{.x = std::lround(layout::kVisualiserArea.left * scale_),
               .y = std::lround(layout::kVisualiserArea.top * scale_)};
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
    whole_ = true;
  }
}

// The texture a shared picture is copied into: the ring's size and format.
bool CastComposer::keep_like(const video::SharedRing& ring) {
  if (kept_texture_ != nullptr) {
    D3D11_TEXTURE2D_DESC held{};
    kept_texture_->GetDesc(&held);
    if (held.Width == ring.width && held.Height == ring.height && held.Format == ring.format) {
      return true;
    }
  }
  kept_.Reset();
  kept_texture_.Reset();
  if (visual_ != uploaded_.Get()) {
    visual_ = nullptr;
  }
  D3D11_TEXTURE2D_DESC description{};
  description.Width = ring.width;
  description.Height = ring.height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = ring.format;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  const D2D1_BITMAP_PROPERTIES1 properties{
      .pixelFormat = D2D1::PixelFormat(ring.format, D2D1_ALPHA_MODE_IGNORE),
      .dpiX = kPlainDpi,
      .dpiY = kPlainDpi,
      .bitmapOptions = D2D1_BITMAP_OPTIONS_NONE,
      .colorContext = nullptr};
  ComPtr<IDXGISurface> surface;
  if (device_->CreateTexture2D(&description, nullptr, kept_texture_.GetAddressOf()) < 0 ||
      kept_texture_.As(&surface) < 0 ||
      context_->CreateBitmapFromDxgiSurface(surface.Get(), &properties, &kept_) < 0) {
    kept_.Reset();
    kept_texture_.Reset();
    return fail("The visualizer's picture could not be kept on the encoder's graphics card.");
  }
  return true;
}

bool CastComposer::take_shared(const video::SharedPicture& picture) {
  if (picture.ring != ring_) {
    opened_ = {};
    ring_ = picture.ring;
  }
  if (!keep_like(*ring_)) {
    return false;
  }
  Opened& opened = opened_.at(picture.slot);
  if (opened.texture == nullptr) {
    ComPtr<ID3D11Device1> device;
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
    void** const out = reinterpret_cast<void**>(opened.texture.GetAddressOf());
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    if (device_.As(&device) < 0 ||
        device->OpenSharedResource1(ring_->handles.at(picture.slot), IID_ID3D11Texture2D, out) < 0 ||
        opened.texture.As(&opened.lock) < 0) {
      opened = {};
      return fail("The visualizer's picture could not be opened on the encoder's graphics card.");
    }
  }
  // Being replaced by a newer one just then: the picture before stays, and the newer
  // one comes with the next frame.
  if (opened.lock->AcquireSync(kFilled, kNoWait) != S_OK) {
    return false;
  }
  ComPtr<ID3D11DeviceContext> immediate;
  device_->GetImmediateContext(immediate.GetAddressOf());
  immediate->CopyResource(kept_texture_.Get(), opened.texture.Get());
  opened.lock->ReleaseSync(kFree);
  visual_ = kept_.Get();
  return true;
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

// A new picture of the visualizer's is taken; otherwise (the layout alone changed) the one
// taken last is drawn again.
void CastComposer::take_new(const HostedFrame& picture) {
  if (picture.number == 0 || picture.number == taken_number_) {
    return;
  }
  if (picture.shared) {
    if (take_shared(*picture.shared)) {
      taken_number_ = picture.number;
    }
  } else if (ID2D1Bitmap1* uploaded = uploaded_bitmap(picture); uploaded != nullptr) {
    visual_ = uploaded;
    taken_number_ = picture.number;
  }
}

ID3D11Texture2D* CastComposer::compose(const layout::NowPlaying& now, const HostedFrame& picture) {
  if (!ready()) {
    return nullptr;
  }
  using Clock = std::chrono::steady_clock;
  const auto micros = [](Clock::time_point from, Clock::time_point to) {
    return static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(to - from).count());
  };
  const Clock::time_point started = Clock::now();
  take_new(picture);
  ID2D1Bitmap1* visual = visual_;
  const bool new_visual = visual != drawn_visual_ || taken_number_ != drawn_number_;
  // The shared picture kept on the card is set in by the conversion, not drawn here.
  const bool fold = fold_ && visual != nullptr && visual == kept_.Get();
  folded_ = fold;
  const Clock::time_point acquired = Clock::now();
  const std::function<void(D2D1_RECT_F)> visualiser = [this, visual, fold](D2D1_RECT_F area) {
    if (visual != nullptr && !fold) {
      context_->DrawBitmap(visual, area, 1.0F, D2D1_INTERPOLATION_MODE_LINEAR, nullptr);
    }
  };
  // Only what changed is drawn again: the text, the cover and the colours are drawn
  // once per change, the visualizer's place per picture, the times per second, the bar
  // when its filled part grows by a pixel.
  const std::uint32_t accent = as_rgb(layout_accent());
  const int bar = layout::Painter::bar_pixels(now, scale_);
  const bool whole =
      whole_ || now.lines != drawn_lines_ || now.playing != drawn_playing_ || accent != drawn_accent_;
  const bool times = now.elapsed != drawn_elapsed_ || now.total != drawn_total_;
  const bool bar_moved = bar != drawn_bar_;
  drawn_visual_ = visual;
  drawn_number_ = taken_number_;
  if (!whole && !times && !bar_moved && (fold || !new_visual)) {
    // Nothing of the layout changed: Direct2D is not asked to do anything.
    timing_ = Timing{.acquire_us = micros(started, acquired), .paint_us = 0, .end_draw_us = 0};
    return output_.Get();
  }
  context_->BeginDraw();
  context_->SetTransform(D2D1::Matrix3x2F::Scale(scale_, scale_));
  if (whole) {
    painter_.paint(*context_.Get(), now, visualiser, true);
  } else {
    if (new_visual && !fold) {
      painter_.paint_part(*context_.Get(), scale_, layout::Painter::Part::Visualiser, now, visualiser);
    }
    if (times) {
      painter_.paint_part(*context_.Get(), scale_, layout::Painter::Part::Times, now, visualiser);
    }
    if (bar_moved) {
      painter_.paint_part(*context_.Get(), scale_, layout::Painter::Part::Bar, now, visualiser);
    }
  }
  whole_ = false;
  drawn_lines_ = now.lines;
  drawn_playing_ = now.playing;
  drawn_accent_ = accent;
  drawn_elapsed_ = now.elapsed;
  drawn_total_ = now.total;
  drawn_bar_ = bar;
  const Clock::time_point painted = Clock::now();
  const HRESULT drawn = context_->EndDraw();
  timing_ = Timing{.acquire_us = micros(started, acquired),
                   .paint_us = micros(acquired, painted),
                   .end_draw_us = micros(painted, Clock::now())};
  if (drawn < 0) {
    whole_ = true;  // what the picture holds is not known any more
    (void)fail("The cast picture could not be drawn.");
    return nullptr;
  }
  return output_.Get();
}

}  // namespace foc
