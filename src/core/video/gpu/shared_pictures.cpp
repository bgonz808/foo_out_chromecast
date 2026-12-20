#include "shared_pictures.h"

#include <Windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "core/sync.h"

#include "core/timing/life_stages.h"

namespace foc::video {

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kFree = 0;    // the writer's key
constexpr UINT kFilled = 1;  // the reader's key
constexpr DWORD kNoWait = 0;

}  // namespace

struct RingMaker::Offer {
  std::uint64_t card = 0;
  ComPtr<ID3D11Device> device;
};

namespace {

// The readers' offers, the latest last.
struct Offers {
  Mutex mutex;
  std::vector<std::shared_ptr<const RingMaker::Offer>> all FOC_GUARDED_BY(mutex);
};

Offers& offers() {
  static Offers kept;
  return kept;
}

// The latest offer for `card`, if any.
std::shared_ptr<const RingMaker::Offer> offer_on(std::uint64_t card) {
  Offers& kept = offers();
  const MutexLock lock(kept.mutex);
  const auto found = std::ranges::find_if(kept.all.rbegin(), kept.all.rend(),
                                          [card](const auto& offer) { return offer->card == card; });
  return found == kept.all.rend() ? nullptr : *found;
}

}  // namespace

RingMaker::RingMaker(ID3D11Device& reader) {
  const std::optional<std::uint64_t> card = card_of(reader);
  if (!card) {
    return;
  }
  auto offer = std::make_shared<Offer>();
  offer->card = *card;
  offer->device = &reader;
  offer_ = std::move(offer);
  Offers& kept = offers();
  const MutexLock lock(kept.mutex);
  kept.all.push_back(offer_);
}

RingMaker::~RingMaker() {
  if (offer_ == nullptr) {
    return;
  }
  Offers& kept = offers();
  const MutexLock lock(kept.mutex);
  std::erase(kept.all, offer_);
}

ComPtr<ID3D11Texture2D> texture_on(ID3D11Device& device, const SharedRing& ring, std::size_t slot) {
  if (ring.maker.Get() == &device) {
    return ring.textures.at(slot);
  }
  ComPtr<ID3D11Device1> opener;
  ComPtr<ID3D11Texture2D> opened;
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  void** const out = reinterpret_cast<void**>(opened.GetAddressOf());
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (device.QueryInterface(IID_ID3D11Device1, &opener) < 0 ||
      opener->OpenSharedResource1(ring.handles.at(slot), IID_ID3D11Texture2D, out) < 0) {
    return nullptr;
  }
  return opened;
}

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

// (Its textures are let go of here; the card frees them when the device next works.)
SharedPictureRing::~SharedPictureRing() {
  if (ring_ == nullptr) {
    return;
  }
  const life_stages::Timed timed(life_stages::Part::Ring, life_stages::Way::LetGo);
  slots_ = {};
  ring_.reset();
}

bool SharedPictureRing::fill(ID3D11Device& device, ID3D11Device& maker, const D3D11_TEXTURE2D_DESC& shared,
                             SharedRing& ring) {
  for (std::size_t index = 0; index < kSharedSlots; ++index) {
    ComPtr<IDXGIResource1> resource;
    if (maker.CreateTexture2D(&shared, nullptr, ring.textures.at(index).GetAddressOf()) < 0 ||
        ring.textures.at(index).As(&resource) < 0 ||
        resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr,
                                     &ring.handles.at(index)) < 0) {
      slots_ = {};
      return false;
    }
  }
  ring.maker = &maker;
  // Opened here before anything is written to them (see the head of shared_pictures.h).
  for (std::size_t index = 0; index < kSharedSlots; ++index) {
    Slot& slot = slots_.at(index);
    slot.texture = texture_on(device, ring, index);
    if (slot.texture == nullptr || slot.texture.As(&slot.lock) < 0) {
      slots_ = {};
      return false;
    }
  }
  return true;
}

bool SharedPictureRing::make(ID3D11Device& device, const D3D11_TEXTURE2D_DESC& like) {
  const life_stages::Timed timed(life_stages::Part::Ring, life_stages::Way::SetUp);
  ring_.reset();
  slots_ = {};
  context_.Reset();
  device_.Reset();
  card_.reset();
  card_ = card_of(device);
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
  auto ring = std::make_shared<SharedRing>();
  if (reader_ != nullptr) {
    // On the reader named (make_on), on this card: there or not at all.
    if (!card_ || card_of(*reader_.Get()) != card_ || !fill(device, *reader_.Get(), shared, *ring)) {
      card_.reset();
      return false;
    }
  } else if (const std::shared_ptr<const RingMaker::Offer> reader = card_ ? offer_on(*card_) : nullptr;
             reader == nullptr || !fill(device, *reader->device.Get(), shared, *ring)) {
    // On the reader's device if one offers to make them on this card; else (or if that
    // fails: a drawing device that cannot open them) on the drawing device itself.
    ring = std::make_shared<SharedRing>();
    if (!fill(device, device, shared, *ring)) {
      card_.reset();
      return false;
    }
  }
  ring->width = like.Width;
  ring->height = like.Height;
  ring->format = like.Format;
  device.GetImmediateContext(context_.GetAddressOf());
  device_ = &device;
  ring_ = std::move(ring);
  next_ = 0;
  return true;
}

void SharedPictureRing::make_on(ID3D11Device* reader) {
  if (reader == reader_.Get()) {
    return;
  }
  reader_ = reader;
  slots_ = {};  // (made again at the next picture; a reader keeps the textures it holds)
  ring_.reset();
  broken_ = false;
}

std::optional<SharedPicture> SharedPictureRing::put(ID3D11Texture2D& source, UINT roll) {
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
    const auto copy = [&] {
      if (roll == 0 || roll >= description.Width) {
        context_->CopyResource(slot.texture.Get(), &source);
        return;
      }
      // Round: the source's columns from `roll` on first, then those before it.
      const D3D11_BOX after{.left = roll,
                            .top = 0,
                            .front = 0,
                            .right = description.Width,
                            .bottom = description.Height,
                            .back = 1};
      const D3D11_BOX before{
          .left = 0, .top = 0, .front = 0, .right = roll, .bottom = description.Height, .back = 1};
      context_->CopySubresourceRegion(slot.texture.Get(), 0, 0, 0, 0, &source, 0, &after);
      context_->CopySubresourceRegion(slot.texture.Get(), 0, description.Width - roll, 0, 0, &source, 0,
                                      &before);
    };
    if (!slot.written) {
      // (The processor's part of a texture's first use; the card's own comes after it.)
      const life_stages::Timed timed(life_stages::Part::RingFirstWrite, life_stages::Way::SetUp);
      copy();
      slots_.at(index).written = true;
    } else {
      copy();
    }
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
