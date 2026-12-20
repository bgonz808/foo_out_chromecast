#include "place_overlay.h"

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <d2d1helper.h>
#include <dwrite.h>

#include <algorithm>
#include <cmath>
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

void PlaceOverlay::set_spectrum(bool on) noexcept {
  if (on != spectrum_) {
    spectrum_ = on;
    levels_ = {};
    changed_ = true;
  }
}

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

void PlaceOverlay::update(const visualisation_stream::ptr& stream) {
  constexpr unsigned kFftSize = 2048;
  constexpr double kFloorDecibels = -72.0;
  constexpr double kDecibelsPerDecade = 20.0;
  constexpr double kSmallest = 1e-9;
  if (!spectrum_) {
    return;
  }
  std::array<float, kBars> levels{};
  double now = 0.0;
  if (stream.is_valid() && stream->get_absolute_time(now) &&
      stream->get_spectrum_absolute(chunk_, now, kFftSize)) {
    const std::size_t channels = chunk_.get_channel_count();
    const std::size_t bins = chunk_.get_sample_count();
    const audio_sample* data = chunk_.get_data();
    for (std::size_t bar = 0; channels != 0 && bins >= kBars && bar < kBars; ++bar) {
      // Bars cover equal ratios of frequency, not equal numbers of bins.
      const auto from =
          static_cast<std::size_t>(std::pow(static_cast<double>(bins), static_cast<double>(bar) / kBars));
      const auto until =
          std::max(from + 1, static_cast<std::size_t>(
                                 std::pow(static_cast<double>(bins), static_cast<double>(bar + 1) / kBars)));
      double peak = 0.0;
      for (std::size_t bin = from; bin < std::min(until, bins); ++bin) {
        for (std::size_t channel = 0; channel < channels; ++channel) {
          // bins x channels samples lie at `data`.
          // A sample is a float on 32-bit builds and a double on 64-bit ones.
          // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic,readability-redundant-casting)
          const auto magnitude = static_cast<double>(std::abs(data[(bin * channels) + channel]));
          peak = std::max(peak, magnitude);
        }
      }
      const double decibels = kDecibelsPerDecade * std::log10(std::max(peak, kSmallest));
      levels.at(bar) =
          static_cast<float>(std::clamp((decibels - kFloorDecibels) / -kFloorDecibels, 0.0, 1.0));
    }
  }
  if (levels != levels_) {
    levels_ = levels;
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

void PlaceOverlay::fill(ID2D1DeviceContext& context, D2D1_RECT_F area, std::uint32_t colour) {
  brush_->SetColor(D2D1::ColorF(colour));
  context.FillRectangle(area, brush_.Get());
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
  constexpr float kGap = 6.0F;
  constexpr std::uint32_t kLow = 0x2F6FED;
  constexpr std::uint32_t kHigh = 0x8FD3FF;
  constexpr float kLoud = 0.5F;  // bars above half height are drawn brighter
  changed_ = false;
  if (!prepare(context)) {
    return;
  }
  if (spectrum_ && !picture) {
    const float bar_width =
        ((area.right - area.left) - (kGap * static_cast<float>(kBars - 1))) / static_cast<float>(kBars);
    for (std::size_t bar = 0; bar < kBars; ++bar) {
      const float level = levels_.at(bar);
      const float left = area.left + (static_cast<float>(bar) * (bar_width + kGap));
      const float top = area.bottom - ((area.bottom - area.top) * level);
      if (level > 0.0F) {
        fill(context, D2D1::RectF(left, top, left + bar_width, area.bottom), level > kLoud ? kHigh : kLow);
      }
    }
    say(context, problem_, area, DWRITE_TEXT_ALIGNMENT_LEADING);
  }
  say(context, note_, area, DWRITE_TEXT_ALIGNMENT_TRAILING);
}

}  // namespace foc::preview
