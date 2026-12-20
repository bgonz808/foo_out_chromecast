// Pictures handed from one graphics device to another without leaving the graphics
// card (zero copy).
//
// The drawing side (a visualizer's device, at its Present) copies each finished picture
// into a small ring of textures shared by NT handle with the reading side (the
// encoder's device). The textures are made on the READING device (it offers to: see
// RingMaker) and opened on the drawing one, which therefore opens each before it first
// writes to it. The other way round - made by the drawing device, opened by the reader
// when a picture comes - the textures are never freed: a shared texture that another
// device opens after it was written to stays on the card for the life of the process
// (Intel Iris Xe, 2026-11-30; tests/test_card_memory.cpp). Without an offer the drawing
// device still makes them itself (tests; a reader of another kind).
//
// Each texture is guarded by a keyed mutex, which also orders the two devices' work on
// the card:
//   key 0 - free: the writer may fill it;
//   key 1 - holds a finished picture: the reader may take it (or the writer replace it
//           with a newer one, if nobody has read it yet).
// Neither side ever waits for the other on the processor: the writer skips a texture
// being read, and the reader is only ever told of filled ones.
#pragma once

#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

#include "core/diagnostics/resource_ledger.h"

namespace foc::video {

inline constexpr std::size_t kSharedSlots = 3;

// One ring's textures: as their maker has them, and their NT handles for anyone else
// (closed when the last holder lets go, so a handle is never reused while someone may
// still open it). A reader on the maker's device takes `textures` as they are.
struct SharedRing {
  SharedRing() = default;
  ~SharedRing();
  SharedRing(const SharedRing&) = delete;
  SharedRing& operator=(const SharedRing&) = delete;
  SharedRing(SharedRing&&) = delete;
  SharedRing& operator=(SharedRing&&) = delete;

  std::array<HANDLE, kSharedSlots> handles{};
  std::array<Microsoft::WRL::ComPtr<ID3D11Texture2D>, kSharedSlots> textures;
  Microsoft::WRL::ComPtr<ID3D11Device> maker;  // the device `textures` are on
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;  // B8G8R8A8_UNORM or R8G8B8A8_UNORM
  resources::Counted<resources::Kind::Ring> counted;
};

// A finished picture, in slot `slot` of `ring`.
struct SharedPicture {
  std::shared_ptr<const SharedRing> ring;
  std::size_t slot = 0;
};

// A reader's offer to make the rings of its card on its own device, for as long as this
// lives (the picture's pipeline holds one beside its encoder). Rings made meanwhile for
// a drawing device on that card are made on `reader`; the latest offer for a card
// counts.
class RingMaker {
 public:
  explicit RingMaker(ID3D11Device& reader);
  ~RingMaker();
  RingMaker(const RingMaker&) = delete;
  RingMaker& operator=(const RingMaker&) = delete;
  RingMaker(RingMaker&&) = delete;
  RingMaker& operator=(RingMaker&&) = delete;

  struct Offer;

 private:
  std::shared_ptr<const Offer> offer_;
};

// `ring`'s texture in `slot` as `device` is to use it: the maker's own on the maker's
// device, else opened there by its handle. Null if it cannot be opened.
[[nodiscard]] Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_on(ID3D11Device& device, const SharedRing& ring,
                                                                 std::size_t slot);

// The writing side: used on the drawing device's thread only.
class SharedPictureRing {
 public:
  SharedPictureRing() = default;
  ~SharedPictureRing();
  SharedPictureRing(const SharedPictureRing&) = delete;
  SharedPictureRing& operator=(const SharedPictureRing&) = delete;
  SharedPictureRing(SharedPictureRing&&) = delete;
  SharedPictureRing& operator=(SharedPictureRing&&) = delete;

  // Copies `source` (a finished picture, B8G8R8A8 or R8G8B8A8, one sample a pixel) into
  // a free texture on the card; the picture as handed over, or none (every texture is
  // being read, or they could not be made). `roll`: the picture's first column is the
  // source's column `roll`, the columns before it its last (a scrolling canvas kept
  // round and round, see canvas_card.h) - put straight in the copy, which costs the same.
  [[nodiscard]] std::optional<SharedPicture> put(ID3D11Texture2D& source, UINT roll = 0);

  // For whoever draws a picture into a slot itself, instead of having put() copy one
  // there (an OpenGL visualizer's, through its Direct3D interop). ready(): the ring is
  // made for pictures of this size and format on `device` (false: it cannot share;
  // broken()). begin(): a slot to draw into - its texture is the caller's until end()
  // hands the picture over or give_up() leaves the slot free; none if no slot is free
  // just then.
  struct Writing {
    std::size_t slot = 0;
    ID3D11Texture2D* texture = nullptr;
  };
  [[nodiscard]] bool ready(ID3D11Device& device, UINT width, UINT height, DXGI_FORMAT format);
  [[nodiscard]] std::optional<Writing> begin();
  [[nodiscard]] SharedPicture end(std::size_t slot);
  void give_up(std::size_t slot);

  // The textures are made on `reader` from now on - a reader on the source's card that
  // is not the card's offer (RingMaker): the Chromecast preview, shown the cast's own
  // pictures - or not at all (on the source's own device they would never be freed once
  // the reader opened them). Null: the card's offer again.
  void make_on(ID3D11Device* reader);

  // The card the textures are on (the source's device's), once made (see card_id()).
  [[nodiscard]] std::optional<std::uint64_t> card() const noexcept { return card_; }
  // The textures could not be made on the source's device (it cannot share them).
  [[nodiscard]] bool broken() const noexcept { return broken_; }

 private:
  struct Slot {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<IDXGIKeyedMutex> lock;
    bool written = false;  // a picture has been copied into it
  };

  [[nodiscard]] bool make(ID3D11Device& device, const D3D11_TEXTURE2D_DESC& like);
  // The ring's textures made on `maker` and, if that is another device, opened on
  // `device`. False if any step fails (nothing is kept).
  [[nodiscard]] bool fill(ID3D11Device& device, ID3D11Device& maker, const D3D11_TEXTURE2D_DESC& shared,
                          SharedRing& ring);

  std::array<Slot, kSharedSlots> slots_;
  std::shared_ptr<SharedRing> ring_;
  Microsoft::WRL::ComPtr<ID3D11Device> reader_;  // make_on's; null: the card's offer
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  std::optional<std::uint64_t> card_;
  std::size_t next_ = 0;
  bool broken_ = false;
};

// A graphics card, as one number (its LUID: high part, low part).
[[nodiscard]] constexpr std::uint64_t card_id(const LUID& card) noexcept {
  constexpr unsigned kHalf = 32;
  return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(card.HighPart)) << kHalf) | card.LowPart;
}

// The card a device is on.
[[nodiscard]] std::optional<std::uint64_t> card_of(ID3D11Device& device);

}  // namespace foc::video
