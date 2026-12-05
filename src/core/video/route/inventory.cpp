#include "core/video/route/inventory.h"

#include <Windows.h>

#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <span>

#include "core/video/codec.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/gpu/shared_pictures.h"
#include "core/video/route/route_plan.h"

namespace foc::video::route {

Inventory take_inventory(Codec codec, std::uint32_t width, std::uint32_t height, bool layout) {
  Inventory inventory;
  inventory.width = width;
  inventory.height = height;
  inventory.layout = layout;
  const EncoderCards encoders = encoder_cards(codec);
  inventory.software_encoder = encoders.software;
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  if (CreateDXGIFactory1(IID_IDXGIFactory1, reinterpret_cast<void**>(factory.GetAddressOf())) < 0) {
    return inventory;
  }
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  for (UINT index = 0; inventory.card_count < kMostCards &&
                       factory->EnumAdapters1(index, adapter.ReleaseAndGetAddressOf()) >= 0;
       ++index) {
    DXGI_ADAPTER_DESC1 description{};
    if (adapter->GetDesc1(&description) < 0 || (description.Flags & static_cast<UINT>(DXGI_ADAPTER_FLAG_SOFTWARE)) != 0) {
      continue;
    }
    const std::uint64_t id = card_id(description.AdapterLuid);
    const auto listed = std::span(encoders.cards).first(encoders.count);
    inventory.cards.at(inventory.card_count++) =
        Card{.id = id, .vendor = description.VendorId, .encodes = std::ranges::find(listed, id) != listed.end()};
  }
  return inventory;
}

std::uint8_t card_index(const Inventory& inventory, std::uint64_t card) noexcept {
  for (std::uint8_t index = 0; index < std::min(inventory.card_count, kMostCards); ++index) {
    if (inventory.cards.at(index).id == card) {
      return index;
    }
  }
  return kProcessor;
}

}  // namespace foc::video::route
