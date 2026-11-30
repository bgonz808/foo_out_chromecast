#include "shared_pictures.h"

#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstddef>
#include <memory>
#include <optional>

namespace foc::video {

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kFree = 0;    // the writer's key
constexpr UINT kFilled = 1;  // the reader's key
constexpr DWORD kNoWait = 0;

}  // namespace

SharedRing::~SharedRing() {
  for (HANDLE handle : handles) {
    if (handle != nullptr) {
      CloseHandle(handle);
    }
  }
}

std::optional<std::uint64_t> card_of(ID3D11Device& device) {
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC description{};
  if (device.QueryInterface(IID_IDXGIDevice, &dxgi) < 0 || dxgi->GetAdapter(&adapter) < 0 ||
      adapter->GetDesc(&description) < 0) {
    return std::nullopt;
  }
  return card_id(description.AdapterLuid);
}

bool SharedPictureRing::make(ID3D11Device& device, const D3D11_TEXTURE2D_DESC& like) {
  ring_.reset();
  slots_ = {};
  context_.Reset();
  device_.Reset();
  card_.reset();
  auto ring = std::make_shared<SharedRing>();
  ring->width = like.Width;
  ring->height = like.Height;
  ring->format = like.Format;
  D3D11_TEXTURE2D_DESC shared{};
  shared.Width = like.Width;
  shared.Height = like.Height;
  shared.MipLevels = 1;
  shared.ArraySize = 1;
  shared.Format = like.Format;
  shared.SampleDesc.Count = 1;
  shared.Usage = D3D11_USAGE_DEFAULT;
  shared.BindFlags =
      static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE) | static_cast<UINT>(D3D11_BIND_RENDER_TARGET);
  shared.MiscFlags = static_cast<UINT>(D3D11_RESOURCE_MISC_SHARED_NTHANDLE) |
                     static_cast<UINT>(D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX);
  for (std::size_t index = 0; index < kSharedSlots; ++index) {
    Slot& slot = slots_.at(index);
    ComPtr<IDXGIResource1> resource;
    if (device.CreateTexture2D(&shared, nullptr, slot.texture.GetAddressOf()) < 0 ||
        slot.texture.As(&slot.lock) < 0 || slot.texture.As(&resource) < 0 ||
        resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr,
                                     &ring->handles.at(index)) < 0) {
      slots_ = {};
      return false;
    }
  }
  device.GetImmediateContext(context_.GetAddressOf());
  device_ = &device;
  card_ = card_of(device);
  ring_ = std::move(ring);
  next_ = 0;
  return true;
}

std::optional<SharedPicture> SharedPictureRing::put(ID3D11Texture2D& source) {
  D3D11_TEXTURE2D_DESC description{};
  source.GetDesc(&description);
  if (description.SampleDesc.Count != 1 || (description.Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
                                            description.Format != DXGI_FORMAT_R8G8B8A8_UNORM)) {
    return std::nullopt;
  }
  ComPtr<ID3D11Device> device;
  source.GetDevice(&device);
  const bool remake = ring_ == nullptr || device.Get() != device_.Get() ||
                      ring_->width != description.Width || ring_->height != description.Height ||
                      ring_->format != description.Format;
  if (remake && !make(*device.Get(), description)) {
    broken_ = true;
    return std::nullopt;
  }
  for (std::size_t tried = 0; tried < kSharedSlots; ++tried) {
    const std::size_t index = next_;
    next_ = (next_ + 1) % kSharedSlots;
    const Slot& slot = slots_.at(index);
    // Free, or holding a picture nobody has taken yet (replaced by this newer one). One
    // being read answers neither at once (WAIT_TIMEOUT is a success code: S_OK only).
    if (slot.lock->AcquireSync(kFree, kNoWait) != S_OK && slot.lock->AcquireSync(kFilled, kNoWait) != S_OK) {
      continue;
    }
    context_->CopyResource(slot.texture.Get(), &source);
    slot.lock->ReleaseSync(kFilled);
    return SharedPicture{.ring = ring_, .slot = index};
  }
  return std::nullopt;
}

bool SharedPictureRing::ready(ID3D11Device& device, UINT width, UINT height, DXGI_FORMAT format) {
  if (ring_ != nullptr && device_.Get() == &device && ring_->width == width && ring_->height == height &&
      ring_->format == format) {
    return true;
  }
  D3D11_TEXTURE2D_DESC like{};
  like.Width = width;
  like.Height = height;
  like.Format = format;
  if (!make(device, like)) {
    broken_ = true;
    return false;
  }
  return true;
}

std::optional<SharedPictureRing::Writing> SharedPictureRing::begin() {
  if (ring_ == nullptr) {
    return std::nullopt;
  }
  for (std::size_t tried = 0; tried < kSharedSlots; ++tried) {
    const std::size_t index = next_;
    next_ = (next_ + 1) % kSharedSlots;
    const Slot& slot = slots_.at(index);
    if (slot.lock->AcquireSync(kFree, kNoWait) != S_OK && slot.lock->AcquireSync(kFilled, kNoWait) != S_OK) {
      continue;  // (being read)
    }
    return Writing{.slot = index, .texture = slot.texture.Get()};
  }
  return std::nullopt;
}

SharedPicture SharedPictureRing::end(std::size_t slot) {
  slots_.at(slot).lock->ReleaseSync(kFilled);
  return SharedPicture{.ring = ring_, .slot = slot};
}

void SharedPictureRing::give_up(std::size_t slot) {
  slots_.at(slot).lock->ReleaseSync(kFree);
}

}  // namespace foc::video
