// What the Chromecast preview draws in the visualizer's place of the cast's own picture (through
// CastComposer::Overlay), on its picture thread: the built-in spectrum standing in for a
// visualizer, a problem said there (the chosen visualizer could not be started), and, over the
// cast's own pictures, how far ahead of the TV they are. Nothing else of the picture is the
// preview's. Nothing is allocated per picture: the spectrum's sound and the levels are kept, and
// a text is laid out again only when it changes.
#pragma once

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "component/video/compose/cast_composer.h"

namespace foc::preview {

class PlaceOverlay final : public CastComposer::Overlay {
 public:
  PlaceOverlay() = default;
  ~PlaceOverlay() override = default;
  PlaceOverlay(const PlaceOverlay&) = delete;
  PlaceOverlay& operator=(const PlaceOverlay&) = delete;
  PlaceOverlay(PlaceOverlay&&) = delete;
  PlaceOverlay& operator=(PlaceOverlay&&) = delete;

  // The built-in spectrum is drawn in the place (no visualizer's picture there).
  void set_spectrum(bool on) noexcept;
  // Said in the place, under the spectrum; empty: nothing.
  void set_problem(std::wstring_view problem);
  // Over the cast's own pictures: how far ahead of the TV they are (negative: not known yet);
  // none: nothing said. `none_new`: none new from the cast for this long - said instead.
  void set_ahead(std::optional<double> ahead, std::chrono::seconds none_new = {});
  // The spectrum of what `stream` plays now (before a picture is composed).
  void update(const visualisation_stream::ptr& stream);
  // The composer's device changed: what was made on the last one goes.
  void forget_target() noexcept;

  // The band at the top of `area` (the place) that the note is said in, in the same units.
  [[nodiscard]] static D2D1_RECT_F note_band(D2D1_RECT_F area) noexcept;

  [[nodiscard]] bool changed() noexcept override { return changed_; }
  void paint(ID2D1DeviceContext& context, D2D1_RECT_F area, bool picture) override;

 private:
  static constexpr std::size_t kBars = 64;
  struct Text {
    std::wstring text;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
  };

  [[nodiscard]] bool prepare(ID2D1DeviceContext& context);
  void say(ID2D1DeviceContext& context, Text& text, D2D1_RECT_F area, DWRITE_TEXT_ALIGNMENT alignment);
  void fill(ID2D1DeviceContext& context, D2D1_RECT_F area, std::uint32_t colour);

  std::array<float, kBars> levels_{};  // 0-1
  audio_chunk_impl chunk_;             // kept between pictures: its memory is reused
  Text problem_;
  Text note_;
  std::array<wchar_t, 64> note_text_{};
  Microsoft::WRL::ComPtr<IDWriteFactory> text_factory_;
  Microsoft::WRL::ComPtr<IDWriteTextFormat> format_;
  Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
  bool spectrum_ = false;
  bool changed_ = true;
};

}  // namespace foc::preview
