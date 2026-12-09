#include "core/video/route/inventory.h"

#include <Windows.h>

#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "core/video/codec.h"
#include "core/video/encode/video_encoder.h"
#include "core/video/gpu/shared_pictures.h"
#include "core/video/route/route_plan.h"
#include "core/sync.h"

namespace foc::video::route {
namespace {

constexpr std::size_t kCodecs = 2;

// The encoders found for the cards as they were (by id, in order), by codec. A few dozen
// bytes, no handles: kept for the process.
struct Remembered {
  Mutex mutex;
  std::array<std::uint64_t, kMostCards> cards FOC_GUARDED_BY(mutex){};
  std::uint8_t count FOC_GUARDED_BY(mutex) = 0;
  std::array<std::optional<EncoderCards>, kCodecs> encoders FOC_GUARDED_BY(mutex);
};

Remembered& remembered() {
  // Never destroyed: a picture may start while the DLL's statics go.
  static Remembered& kept = *new Remembered;  // NOLINT(cppcoreguidelines-owning-memory)
  return kept;
}

// The encoders for `inventory`'s cards: as remembered, or listed (and remembered).
EncoderCards encoders_for(const Inventory& inventory, Codec codec, bool& listed) {
  Remembered& memory = remembered();
  const MutexLock lock(memory.mutex);
  const auto now = std::span(inventory.cards).first(inventory.card_count);
  const bool same_cards = memory.count == inventory.card_count &&
                          std::ranges::equal(std::span(memory.cards).first(memory.count), now,
                                             [](std::uint64_t id, const Card& card) { return id == card.id; });
  if (!same_cards) {
    memory.count = inventory.card_count;
    std::ranges::transform(now, memory.cards.begin(), [](const Card& card) { return card.id; });
    memory.encoders = {};
  }
  std::optional<EncoderCards>& kept = memory.encoders.at(static_cast<std::size_t>(codec));
  listed = !kept.has_value();
  if (listed) {
    kept = encoder_cards(codec);
  }
  return *kept;
}

// The graphics cards, in Windows' order (the software renderer left out), into `inventory`.
void list_cards(Inventory& inventory) {
  // A card with little memory of its own shares the processor's (integrated: Intel's Iris
  // Xe says 128 MB; a discrete card, gigabytes).
  constexpr SIZE_T kOwnMemory = SIZE_T{512} * 1024 * 1024;
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  if (CreateDXGIFactory1(IID_IDXGIFactory1, reinterpret_cast<void**>(factory.GetAddressOf())) >= 0) {
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    for (UINT index = 0; inventory.card_count < kMostCards &&
                         factory->EnumAdapters1(index, adapter.ReleaseAndGetAddressOf()) >= 0;
         ++index) {
      DXGI_ADAPTER_DESC1 description{};
      if (adapter->GetDesc1(&description) < 0 ||
          (description.Flags & static_cast<UINT>(DXGI_ADAPTER_FLAG_SOFTWARE)) != 0) {
        continue;
      }
      inventory.cards.at(inventory.card_count++) = Card{.id = card_id(description.AdapterLuid),
                                                        .vendor = description.VendorId,
                                                        .shared_memory = description.DedicatedVideoMemory < kOwnMemory};
    }
  }
}

}  // namespace

Taken take_inventory(Codec codec, std::uint32_t width, std::uint32_t height, std::uint32_t frames_per_second,
                     bool layout) {
  Taken taken;
  Inventory& inventory = taken.inventory;
  inventory.width = width;
  inventory.height = height;
  inventory.frames_per_second = frames_per_second;
  inventory.layout = layout;
  inventory.processors = std::max<DWORD>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS), 1);
  list_cards(inventory);
  const EncoderCards encoders = encoders_for(inventory, codec, taken.encoders_listed);
  inventory.software_encoder = encoders.software;
  const auto listed = std::span(encoders.cards).first(encoders.count);
  for (Card& card : std::span(inventory.cards).first(inventory.card_count)) {
    card.encodes = std::ranges::find(listed, card.id) != listed.end() && !encoder_refused(card.id, codec);
  }
  return taken;
}

std::uint8_t card_index(const Inventory& inventory, std::uint64_t card) noexcept {
  for (std::uint8_t index = 0; index < std::min(inventory.card_count, kMostCards); ++index) {
    if (inventory.cards.at(index).id == card) {
      return index;
    }
  }
  return kProcessor;
}

std::optional<std::uint64_t> first_card() {
  Inventory inventory;
  list_cards(inventory);
  return inventory.card_count > 0 ? std::optional(inventory.cards.at(0).id) : std::nullopt;
}

}  // namespace foc::video::route
