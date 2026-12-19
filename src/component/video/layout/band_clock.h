// How long the card takes over each step of layout C's band: timestamps on the card between the
// steps (Direct3D 11 queries), read back a few pictures later without waiting for them. One band in
// kEvery is timed: the steps' work is flushed to the card at each mark, which a band drawn whole in
// one batch would not do - so the timed ones cost more than the rest, and few are timed (2026-12-18,
// 2160p60: a timed band's drawing 0.35-0.65 ms longer on the processor, mostly waiting for the device
// the encoder shares; the card's own load the same).
// What they say goes to the Render page (the card's steps) and to the band's quality governor.
#pragma once

#include <d2d1_1.h>
#include <d3d10.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace foc::layout {

class BandClock {
 public:
  // The band's steps, in the order they are drawn; each mark ends one.
  enum class Step : std::uint8_t {
    Backdrop,  // the cover's wash behind everything
    Shadows,   // the cases' shadows on it (none drawn flat)
    Cases,     // the cases (or the flat covers' shadows and covers)
    Fill,      // the current cover filling the middle, drawn flat
    Text       // the text, its frost and edges
  };
  static constexpr std::size_t kSteps = 5;
  static constexpr std::uint32_t kEvery = 16;  // one band timed in this many

  // A timed band's steps (microseconds on the card).
  struct Sample {
    std::array<std::uint32_t, kSteps> micros{};
    bool relit = false;  // the band lit again from what was kept (cover_style.h relight): no shadows drawn
  };

  // A band is about to be drawn on `canvas`: timed if its turn has come.
  void begin(ID2D1DeviceContext& canvas);
  // `step` ended (and any before it not marked: they took nothing). `canvas`: Direct2D's queue
  // flushed to the card first (its steps); none for steps drawn on the card directly.
  void mark(Step step, ID2D1DeviceContext* canvas);
  // The band being drawn is lit again from what was kept, not drawn whole.
  void tag_relit() noexcept;
  // The band ended.
  void end();
  // A timed band's steps, once the card has them; the oldest first.
  [[nodiscard]] std::optional<Sample> take();
  // The card is let go (its queries with it).
  void forget() noexcept;

 private:
  struct Frame {
    Microsoft::WRL::ComPtr<ID3D11Query> disjoint;
    std::array<Microsoft::WRL::ComPtr<ID3D11Query>, kSteps + 1> stamps;  // the start, each step's end
    bool pending = false;
    bool relit = false;
  };
  static constexpr std::size_t kRing = 4;

  bool ready(ID2D1DeviceContext& canvas);

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D10Multithread> lock_;
  std::array<Frame, kRing> ring_;
  std::size_t at_ = 0;       // the next frame of the ring to use
  Frame* timing_ = nullptr;  // the band being timed now
  std::size_t marked_ = 0;   // its stamps ended so far
  std::uint32_t countdown_ = 0;
  bool broken_ = false;
};

}  // namespace foc::layout
