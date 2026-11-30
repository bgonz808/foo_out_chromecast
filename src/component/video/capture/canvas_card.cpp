#include "canvas_card.h"

#include <cstdint>

namespace foc {
namespace {

constexpr std::size_t kBytesPerPixel = 4;

}  // namespace

void CanvasCard::painted(const RECT& area) noexcept {
  if (whole_ || IsRectEmpty(&area) != 0) {
    return;
  }
  UnionRect(&dirty_, &dirty_, &area);
}

void CanvasCard::scrolled(const RECT& area, const RECT& limit, int dx, int dy) noexcept {
  if (whole_) {
    return;
  }
  if (moved_ && (EqualRect(&area, &moved_area_) == 0 || EqualRect(&limit, &moved_limit_) == 0)) {
    whole_ = true;  // two different scrolls: not followed here
    return;
  }
  // What was painted before this scroll moved with it (as far as it stays inside).
  if (IsRectEmpty(&dirty_) == 0) {
    RECT inside{};
    if (IntersectRect(&inside, &dirty_, &area) == 0 || EqualRect(&inside, &dirty_) == 0) {
      whole_ = true;  // painted outside what scrolls: not followed here
      return;
    }
    OffsetRect(&dirty_, dx, dy);
    IntersectRect(&dirty_, &dirty_, &limit);
  }
  moved_ = true;
  moved_area_ = area;
  moved_limit_ = limit;
  dx_ += dx;
  dy_ += dy;
}

bool CanvasCard::fit(ID3D11Device& device, int width, int height) {
  if (mirror_ != nullptr && device_.Get() == &device && width == width_ && height == height_) {
    return true;
  }
  mirror_.Reset();
  context_.Reset();
  device_ = &device;
  whole_ = true;
  D3D11_TEXTURE2D_DESC description{};
  description.Width = static_cast<UINT>(width);
  description.Height = static_cast<UINT>(height);
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (device.CreateTexture2D(&description, nullptr, mirror_.GetAddressOf()) < 0) {
    mirror_.Reset();
    return false;
  }
  device.GetImmediateContext(context_.GetAddressOf());
  D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
  overlap_ = device.CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options)) >= 0 &&
             options.CopyWithOverlap != FALSE;
  width_ = width;
  height_ = height;
  return true;
}

void CanvasCard::upload(const std::byte* bits, const RECT& area) {
  const D3D11_BOX box{.left = static_cast<UINT>(area.left),
                      .top = static_cast<UINT>(area.top),
                      .front = 0,
                      .right = static_cast<UINT>(area.right),
                      .bottom = static_cast<UINT>(area.bottom),
                      .back = 1};
  const std::size_t pitch = static_cast<std::size_t>(width_) * kBytesPerPixel;
  // The first pixel of the area; rows lie a canvas row apart.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  const std::byte* first = bits + (static_cast<std::size_t>(area.top) * pitch) +
                           (static_cast<std::size_t>(area.left) * kBytesPerPixel);
  context_->UpdateSubresource(mirror_.Get(), 0, &box, first, static_cast<UINT>(pitch), 0);
}

std::optional<video::SharedPicture> CanvasCard::put(ID3D11Device& device, const std::byte* bits, int width,
                                                    int height) {
  if (cannot_ || bits == nullptr || width <= 0 || height <= 0 || !fit(device, width, height)) {
    return std::nullopt;
  }
  const RECT canvas{.left = 0, .top = 0, .right = width, .bottom = height};
  // A scroll the card cannot do within one texture: everything again.
  if (moved_ && !overlap_) {
    whole_ = true;
  }
  if (whole_) {
    upload(bits, canvas);
  } else {
    if (moved_ && (dx_ != 0 || dy_ != 0)) {
      // What lands inside the limit, taken from where it was.
      RECT to = moved_area_;
      OffsetRect(&to, dx_, dy_);
      RECT bounds{};
      IntersectRect(&bounds, &moved_limit_, &canvas);
      if (IntersectRect(&to, &to, &bounds) != 0) {
        const D3D11_BOX from{.left = static_cast<UINT>(to.left - dx_),
                             .top = static_cast<UINT>(to.top - dy_),
                             .front = 0,
                             .right = static_cast<UINT>(to.right - dx_),
                             .bottom = static_cast<UINT>(to.bottom - dy_),
                             .back = 1};
        const RECT source{
            .left = to.left - dx_, .top = to.top - dy_, .right = to.right - dx_, .bottom = to.bottom - dy_};
        RECT kept{};
        if (IntersectRect(&kept, &source, &canvas) != 0 && EqualRect(&kept, &source) != 0) {
          context_->CopySubresourceRegion(mirror_.Get(), 0, static_cast<UINT>(to.left),
                                          static_cast<UINT>(to.top), 0, mirror_.Get(), 0, &from);
        } else {
          upload(bits, to);  // (it came from outside the canvas: as painted)
        }
      }
    }
    RECT painted_inside{};
    if (IntersectRect(&painted_inside, &dirty_, &canvas) != 0) {
      upload(bits, painted_inside);
    }
  }
  whole_ = false;
  moved_ = false;
  dx_ = 0;
  dy_ = 0;
  dirty_ = RECT{};
  std::optional<video::SharedPicture> picture = ring_.put(*mirror_.Get());
  if (!picture && ring_.broken()) {
    cannot_ = true;
    mirror_.Reset();
  }
  return picture;
}

}  // namespace foc
