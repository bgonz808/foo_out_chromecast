#include "place_overlay.h"

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <d2d1helper.h>
#include <dwrite.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string_view>

namespace foc::preview {
namespace {

constexpr std::uint32_t kDim = 0x8A91A0;
constexpr float kTextSize = 25.0F;   // the layout's smallest (layout_painter.cpp)
constexpr float kTextInset = 12.0F;  // from the place's edges
constexpr float kTextHeight = 42.0F;

}  // namespace

void PlaceOverlay::set_problem(std::wstring_view problem) {
  if (problem != problem_.text) {
    problem_.text = problem;
    problem_.layout.Reset();
    changed_ = true;
  }
}

void PlaceOverlay::set_ahead(std::optional<double> ahead, std::chrono::seconds none_new) {
  std::wstring_view text;
  if (ahead) {
    const auto room = static_cast<std::ptrdiff_t>(note_text_.size());
    auto end = note_text_.begin();
    if (none_new.count() > 0) {
      end =
          std::format_to_n(note_text_.begin(), room, L"The TV's picture: none new for {} s", none_new.count())
              .out;
    } else if (*ahead < 0.0) {
      end = std::format_to_n(note_text_.begin(), room, L"The TV's picture").out;
    } else {
      end = std::format_to_n(note_text_.begin(), room, L"The TV's picture, {:.0f} s ahead", *ahead).out;
    }
    text = std::wstring_view(note_text_.data(), static_cast<std::size_t>(end - note_text_.begin()));
  }
  if (text != note_.text) {
    note_.text = text;
    note_.layout.Reset();
    changed_ = true;
  }
}

D2D1_RECT_F PlaceOverlay::note_band(D2D1_RECT_F area) noexcept {
  return D2D1_RECT_F{.left = area.left,
                     .top = area.top,
                     .right = area.right,
                     .bottom = std::min(area.bottom, area.top + kTextInset + kTextHeight)};
}

void PlaceOverlay::forget_target() noexcept {
  brush_.Reset();
  changed_ = true;
}

bool PlaceOverlay::prepare(ID2D1DeviceContext& context) {
  if (text_factory_ == nullptr) {
    // IDWriteFactory (dwrite.h offers it only through a compiler extension).
    constexpr GUID kTextFactoryId = {
        0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};
    Microsoft::WRL::ComPtr<IUnknown> made;
    if (DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, kTextFactoryId, &made) < 0 ||
        made.As(&text_factory_) < 0 ||
        text_factory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, kTextSize, L"",
                                        &format_) < 0) {
      text_factory_.Reset();
      return false;
    }
    format_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
  }
  return brush_ != nullptr || context.CreateSolidColorBrush(D2D1::ColorF(kDim), &brush_) >= 0;
}

void PlaceOverlay::say(ID2D1DeviceContext& context, Text& text, D2D1_RECT_F area,
                       DWRITE_TEXT_ALIGNMENT alignment) {
  if (text.text.empty()) {
    return;
  }
  const D2D1_RECT_F line{.left = area.left + kTextInset,
                         .top = area.top + kTextInset,
                         .right = area.right - kTextInset,
                         .bottom = area.top + kTextInset + kTextHeight};
  if (text.layout == nullptr &&
      text_factory_->CreateTextLayout(text.text.data(), static_cast<UINT32>(text.text.size()), format_.Get(),
                                      line.right - line.left, line.bottom - line.top, &text.layout) < 0) {
    return;
  }
  text.layout->SetTextAlignment(alignment);
  brush_->SetColor(D2D1::ColorF(kDim));
  context.DrawTextLayout(D2D1::Point2F(line.left, line.top), text.layout.Get(), brush_.Get());
}

void PlaceOverlay::paint(ID2D1DeviceContext& context, D2D1_RECT_F area, bool picture) {
  changed_ = false;
  if (!prepare(context)) {
    return;
  }
  if (!picture) {
    say(context, problem_, area, DWRITE_TEXT_ALIGNMENT_LEADING);
  }
  say(context, note_, area, DWRITE_TEXT_ALIGNMENT_TRAILING);
}

}  // namespace foc::preview
