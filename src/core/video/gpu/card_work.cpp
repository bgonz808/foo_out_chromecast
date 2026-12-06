#include "core/video/gpu/card_work.h"

#include <Windows.h>

#include <d3d10.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "core/video/encode/nv12.h"
#include "core/video/gpu/shared_pictures.h"

namespace foc::video {

using Microsoft::WRL::ComPtr;

ComPtr<ID3D11Device> make_work_device(std::uint64_t card) {
  ComPtr<IDXGIFactory1> factory;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  if (CreateDXGIFactory1(IID_IDXGIFactory1, reinterpret_cast<void**>(factory.GetAddressOf())) < 0) {
    return nullptr;
  }
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT index = 0; factory->EnumAdapters1(index, adapter.ReleaseAndGetAddressOf()) >= 0; ++index) {
    DXGI_ADAPTER_DESC1 description{};
    if (adapter->GetDesc1(&description) < 0 || card_id(description.AdapterLuid) != card) {
      continue;
    }
    const UINT flags = static_cast<UINT>(D3D11_CREATE_DEVICE_VIDEO_SUPPORT) |
                       static_cast<UINT>(D3D11_CREATE_DEVICE_BGRA_SUPPORT);
    ComPtr<ID3D11Device> device;
    if (D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION,
                          device.GetAddressOf(), nullptr, nullptr) < 0) {
      return nullptr;
    }
    if (ComPtr<ID3D10Multithread> threads; device.As(&threads) >= 0) {
      threads->SetMultithreadProtected(TRUE);  // the visualizer's host shares pictures on it from its thread
    }
    return device;
  }
  return nullptr;
}

Nv12Readback::Nv12Readback(ID3D11Device& device, std::uint32_t width, std::uint32_t height)
    : device_(&device), width_(width), height_(height) {
  device.GetImmediateContext(context_.GetAddressOf());
}

bool Nv12Readback::read(ID3D11Texture2D& picture, std::vector<std::byte>& out) {
  if (staging_ == nullptr) {
    D3D11_TEXTURE2D_DESC description{};
    description.Width = width_;
    description.Height = height_;
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = DXGI_FORMAT_NV12;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_STAGING;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (device_->CreateTexture2D(&description, nullptr, staging_.GetAddressOf()) < 0) {
      staging_.Reset();
      return false;
    }
  }
  context_->CopyResource(staging_.Get(), &picture);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped) < 0 || mapped.pData == nullptr) {
    return false;
  }
  // The brightness rows, then the colour rows (half as many) right after them at the same
  // pitch: each row's `width_` bytes, one after another.
  const std::size_t width = width_;
  const std::size_t rows = (std::size_t{height_} * 3) / 2;
  const std::size_t pitch = mapped.RowPitch;
  out.resize(nv12_bytes(width_, height_));
  if (pitch >= width && out.size() >= width * rows) {
    const std::span<const std::byte> in(static_cast<const std::byte*>(mapped.pData), pitch * rows);
    const std::span<std::byte> to(out);
    for (std::size_t row = 0; row < rows; ++row) {
      std::memcpy(to.subspan(row * width, width).data(), in.subspan(row * pitch, width).data(), width);
    }
  }
  context_->Unmap(staging_.Get(), 0);
  return pitch >= width;
}

LateReadback::LateReadback(ID3D11Device& device) : device_(&device) {
  device.GetImmediateContext(context_.GetAddressOf());
}

// The slot's copy into `out`, if the card has finished it; the slot is free again either
// way unless the card is still at it.
bool LateReadback::take(Slot& slot, std::vector<std::uint32_t>& out) {
  D3D11_MAPPED_SUBRESOURCE mapped{};
  const HRESULT result =
      context_->Map(slot.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
    return false;
  }
  slot.queued = false;
  if (result < 0 || mapped.pData == nullptr) {
    return false;
  }
  const std::size_t width = slot.width;
  const std::size_t rows = slot.height;
  const std::size_t pitch = mapped.RowPitch / sizeof(std::uint32_t);
  out.resize(width * rows);
  if (pitch >= width) {
    const std::span<const std::uint32_t> in(static_cast<const std::uint32_t*>(mapped.pData), pitch * rows);
    const std::span<std::uint32_t> to(out);
    for (std::size_t row = 0; row < rows; ++row) {
      std::memcpy(to.subspan(row * width, width).data(), in.subspan(row * pitch, width).data(),
                  width * sizeof(std::uint32_t));
    }
  }
  context_->Unmap(slot.staging.Get(), 0);
  return pitch >= width;
}

bool LateReadback::read(ID3D11Texture2D& picture, std::vector<std::uint32_t>& out, std::uint32_t& width,
                        std::uint32_t& height) {
  Slot& before = slots_.at(1 - next_);
  bool taken = false;
  if (before.queued) {
    if (!take(before, out)) {
      if (before.queued) {
        return false;  // the card is still at it: nothing new queued meanwhile
      }
    } else {
      width = before.width;
      height = before.height;
      taken = true;
    }
  }
  D3D11_TEXTURE2D_DESC description{};
  picture.GetDesc(&description);
  Slot& into = slots_.at(next_);
  if (into.staging == nullptr || into.width != description.Width || into.height != description.Height) {
    into = Slot{};
    description.Usage = D3D11_USAGE_STAGING;
    description.BindFlags = 0;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    description.MiscFlags = 0;
    if (device_->CreateTexture2D(&description, nullptr, into.staging.GetAddressOf()) < 0) {
      into = Slot{};
      return taken;
    }
    into.width = description.Width;
    into.height = description.Height;
  }
  context_->CopyResource(into.staging.Get(), &picture);
  into.queued = true;
  next_ = 1 - next_;
  return taken;
}

}  // namespace foc::video
