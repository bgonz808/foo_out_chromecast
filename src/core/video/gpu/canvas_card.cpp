#include "canvas_card.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <utility>

#include "core/diagnostics/moved_bytes.h"

namespace foc {
namespace {

constexpr std::size_t kBytesPerPixel = 4;
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a test aid, set before a picture starts
std::atomic<bool> g_rolling{true};  // (set_rolling)

}  // namespace

void CanvasCard::set_rolling(bool on) noexcept {
  g_rolling.store(on, std::memory_order_relaxed);
}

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
    why_ = Why::TwoScrolls;
    return;
  }
  // What was painted before this scroll moved with it (as far as it stays inside).
  if (IsRectEmpty(&dirty_) == 0) {
    RECT inside{};
    if (IntersectRect(&inside, &dirty_, &area) == 0 || EqualRect(&inside, &dirty_) == 0) {
      whole_ = true;  // painted outside what scrolls: not followed here
      why_ = Why::PaintedOutside;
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
  scratch_.Reset();
  scratch_width_ = 0;
  scratch_height_ = 0;
  roll_ = 0;
  context_.Reset();
  device_ = &device;
  whole_ = true;
  why_ = Why::New;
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

void CanvasCard::place(const std::byte* bits, const RECT& area) {
  const LONG at = (area.left + roll_) % width_;
  const LONG width = area.right - area.left;
  if (roll_ == 0 || at + width <= width_) {
    upload(bits, area, at);
    return;
  }
  RECT first = area;
  first.right = area.left + (width_ - at);
  RECT second = area;
  second.left = first.right;
  upload(bits, first, at);
  upload(bits, second, 0);
}

void CanvasCard::upload(const std::byte* bits, const RECT& area, LONG to_left) {
  if (to_left < 0) {
    to_left = area.left;
  }
  const int width = area.right - area.left;
  const int height = area.bottom - area.top;
  const std::size_t pitch = static_cast<std::size_t>(width_) * kBytesPerPixel;
  ++figures_.uploads;
  figures_.bytes += static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * kBytesPerPixel;
  moved::add(moved::Stage::CanvasUpload,
             static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * kBytesPerPixel);
  const std::span<const std::byte> canvas(bits, pitch * static_cast<std::size_t>(height_));
  // The area's first pixel; its rows lie a canvas row apart.
  const std::size_t first =
      (static_cast<std::size_t>(area.top) * pitch) + (static_cast<std::size_t>(area.left) * kBytesPerPixel);
  const D3D11_BOX box{.left = static_cast<UINT>(to_left),
                      .top = static_cast<UINT>(area.top),
                      .front = 0,
                      .right = static_cast<UINT>(to_left + width),
                      .bottom = static_cast<UINT>(area.bottom),
                      .back = 1};
  context_->UpdateSubresource(mirror_.Get(), 0, &box, canvas.subspan(first).data(), static_cast<UINT>(pitch),
                              0);
}

// A whole-canvas sideways scroll is kept by rolling the mirror (see the head of
// canvas_card.h); another scroll after a roll is everything again, unrolled.
void CanvasCard::roll_or_unroll(const RECT& canvas, int width) {
  RECT covered{};
  const bool sideways =
      g_rolling.load(std::memory_order_relaxed) && moved_ && !whole_ && dy_ == 0 && dx_ != 0 &&
      std::abs(dx_) < width && IntersectRect(&covered, &moved_area_, &canvas) != 0 &&
      EqualRect(&covered, &canvas) != 0 && IntersectRect(&covered, &moved_limit_, &canvas) != 0 &&
      EqualRect(&covered, &canvas) != 0;
  if (sideways) {
    roll_ = (((roll_ - dx_) % width) + width) % width;
    ++figures_.rolls;
    moved_ = false;
  } else if (moved_ && !whole_ && roll_ != 0) {
    whole_ = true;
    why_ = Why::Unrolled;
  }
}

bool CanvasCard::scratch_for(int width, int height) {
  if (scratch_ != nullptr && width <= scratch_width_ && height <= scratch_height_) {
    return true;
  }
  const int wide = std::min(width_, std::max(width, scratch_width_ + (scratch_width_ / 2)));
  const int high = std::min(height_, std::max(height, scratch_height_ + (scratch_height_ / 2)));
  scratch_.Reset();
  scratch_width_ = 0;
  scratch_height_ = 0;
  D3D11_TEXTURE2D_DESC description{};
  description.Width = static_cast<UINT>(wide);
  description.Height = static_cast<UINT>(high);
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (device_->CreateTexture2D(&description, nullptr, scratch_.GetAddressOf()) < 0) {
    scratch_.Reset();
    return false;
  }
  scratch_width_ = wide;
  scratch_height_ = high;
  return true;
}

void CanvasCard::upload_whole(const std::byte* bits, const RECT& canvas) {
  ++figures_.whole;
  figures_.whole_new += why_ == Why::New ? 1 : 0;
  figures_.whole_two_scrolls += why_ == Why::TwoScrolls ? 1 : 0;
  figures_.whole_painted_outside += why_ == Why::PaintedOutside ? 1 : 0;
  figures_.whole_no_overlap += why_ == Why::NoOverlap ? 1 : 0;
  figures_.whole_unrolled += why_ == Why::Unrolled ? 1 : 0;
  roll_ = 0;
  upload(bits, canvas);
}

// A scroll that is not rolled: what lands inside the limit, moved on the card from where
// it was (or, from outside the canvas, uploaded as painted).
bool CanvasCard::move_on_card(const std::byte* bits, const RECT& canvas) {
  RECT to = moved_area_;
  OffsetRect(&to, dx_, dy_);
  RECT bounds{};
  IntersectRect(&bounds, &moved_limit_, &canvas);
  if (IntersectRect(&to, &to, &bounds) == 0) {
    return true;
  }
  const D3D11_BOX from{.left = static_cast<UINT>(to.left - dx_),
                       .top = static_cast<UINT>(to.top - dy_),
                       .front = 0,
                       .right = static_cast<UINT>(to.right - dx_),
                       .bottom = static_cast<UINT>(to.bottom - dy_),
                       .back = 1};
  const RECT source{
      .left = to.left - dx_, .top = to.top - dy_, .right = to.right - dx_, .bottom = to.bottom - dy_};
  RECT kept{};
  if (IntersectRect(&kept, &source, &canvas) == 0 || EqualRect(&kept, &source) == 0) {
    place(bits, to);  // (it came from outside the canvas: as painted)
    return true;
  }
  const int width = to.right - to.left;
  const int height = to.bottom - to.top;
  if (scratch_for(width, height)) {
    // Out to the scratch, and back where it lands: two copies that never overlap.
    const D3D11_BOX back{.left = 0,
                         .top = 0,
                         .front = 0,
                         .right = static_cast<UINT>(width),
                         .bottom = static_cast<UINT>(height),
                         .back = 1};
    context_->CopySubresourceRegion(scratch_.Get(), 0, 0, 0, 0, mirror_.Get(), 0, &from);
    context_->CopySubresourceRegion(mirror_.Get(), 0, static_cast<UINT>(to.left), static_cast<UINT>(to.top),
                                    0, scratch_.Get(), 0, &back);
    ++figures_.moves;
    return true;
  }
  if (!overlap_) {
    return false;  // no scratch, and the card cannot copy within one texture
  }
  ++figures_.moves;
  ++figures_.moves_onto_itself;
  context_->CopySubresourceRegion(mirror_.Get(), 0, static_cast<UINT>(to.left), static_cast<UINT>(to.top), 0,
                                  mirror_.Get(), 0, &from);
  return true;
}

std::optional<video::SharedPicture> CanvasCard::put(ID3D11Device& device, const std::byte* bits, int width,
                                                    int height) {
  if (cannot_ || bits == nullptr || width <= 0 || height <= 0 || !fit(device, width, height)) {
    return std::nullopt;
  }
  const RECT canvas{.left = 0, .top = 0, .right = width, .bottom = height};
  roll_or_unroll(canvas, width);
  ++figures_.pictures;
  if (whole_) {
    upload_whole(bits, canvas);
  } else {
    if (moved_ && (dx_ != 0 || dy_ != 0) && !move_on_card(bits, canvas)) {
      why_ = Why::NoOverlap;
      upload_whole(bits, canvas);
    }
    RECT painted_inside{};
    if (IntersectRect(&painted_inside, &dirty_, &canvas) != 0) {
      place(bits, painted_inside);
    }
  }
  whole_ = false;
  moved_ = false;
  dx_ = 0;
  dy_ = 0;
  dirty_ = RECT{};
  std::optional<video::SharedPicture> picture = ring_.put(*mirror_.Get(), static_cast<UINT>(roll_));
  if (!picture && ring_.broken()) {
    cannot_ = true;
    mirror_.Reset();
  }
  return picture;
}

}  // namespace foc
