#include "cast_composer.h"

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <d2d1helper.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "component/video/layout/case_style.h"
#include "component/video/layout/flat_style.h"
#include "component/video/layout/layout_scope.h"
#include "component/video/layout_colours.h"
#include "core/timing/life_stages.h"
#include "core/video/layout/band_grid.h"

namespace foc {

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kFree = 0;  // shared_pictures.h's keys
constexpr UINT kFilled = 1;
constexpr DWORD kNoWait = 0;
constexpr float kPlainDpi = 96.0F;
// Drawn into, never drawn from.
constexpr D2D1_BITMAP_OPTIONS kTargetOnly = D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
// ID2D1Factory1's identifier. Its header offers it only through a compiler extension.
constexpr GUID kFactory1Id = {0xbb12d362, 0xdaee, 0x4b9a, {0xaa, 0x1d, 0x14, 0xba, 0x40, 0x1c, 0xfa, 0x1f}};

}  // namespace

SIZE CastComposer::visualiser_size(std::uint32_t width, std::uint32_t height,
                                   const layout::LayoutChoice& choice) {
  if (choice.visual_whole()) {
    return SIZE{.cx = static_cast<LONG>(width), .cy = static_cast<LONG>(height)};
  }
  // (16:9: the height says the scale.)
  const float scale = static_cast<float>(height) / layout::kCanvasHeight;
  const video::layout::Box area = video::layout::visualiser_area(choice.shape());
  return SIZE{.cx = std::lround(area.width() * scale), .cy = std::lround(area.height() * scale)};
}

SIZE CastComposer::bar_size(std::uint32_t width, std::uint32_t height,
                            const video::layout::BandShape& shape) {
  static_cast<void>(width);  // 16:9: the height says the scale
  const float scale = static_cast<float>(height) / layout::kCanvasHeight;
  const video::layout::Box bar = video::layout::band_geometry(shape).bar;
  return SIZE{.cx = std::lround(bar.width() * scale), .cy = std::lround(bar.height() * scale)};
}

POINT CastComposer::visualiser_origin() const noexcept {
  if (under_) {
    return POINT{.x = 0, .y = 0};
  }
  return POINT{.x = std::lround(area_.left * scale_), .y = std::lround(area_.top * scale_)};
}

CastComposer::CastComposer(ID3D11Device& device, std::uint32_t width, std::uint32_t height,
                           const layout::LayoutChoice& choice)
    : device_(&device),
      under_(choice.visual_whole()),
      scale_(static_cast<float>(height) / layout::kCanvasHeight),
      place_(visualiser_size(width, height, choice)) {
  const video::layout::Box area = video::layout::visualiser_area(choice.shape());
  area_ = D2D1::RectF(area.left, area.top, area.right, area.bottom);
  if (choice.layout_c()) {
    // The covers flat (2D), or as jewel cases drawn on this same device (3D).
    std::unique_ptr<layout::CoverStyle> style;
    const layout::CoverLay lay{.fill_edge = choice.fill_edge,
                               .overlap = choice.overlap,
                               .scatter = choice.scatter,
                               .askew = choice.askew,
                               .perspective = choice.perspective};
    if (choice.cases) {
      style = std::make_unique<layout::CaseStyle>(device, choice.cases_look,
                                                  video::layout::band_geometry(choice.shape()), scale_,
                                                  choice.place == video::layout::CoverPlace::Fill, lay);
    } else {
      style = std::make_unique<layout::FlatStyle>(lay);
    }
    layout_c_ = std::make_unique<layout::LayoutC>(choice, std::move(style));
  } else if (under_) {
    constexpr float kPercent = 100.0F;
    painter_.lay_over_visual(static_cast<float>(choice.ground) / kPercent);
  }
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<ID2D1Device> drawing;
  const D2D1_FACTORY_OPTIONS options{.debugLevel = D2D1_DEBUG_LEVEL_NONE};
  // Shared with the encoder's own threads: Direct2D locks around its use of the device.
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  void** const made = reinterpret_cast<void**>(factory_.GetAddressOf());
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, kFactory1Id, &options, made) < 0 ||
      device_.As(&dxgi) < 0 || factory_->CreateDevice(dxgi.Get(), &drawing) < 0 ||
      drawing->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context_) < 0) {
    (void)fail("Direct2D could not be started on the encoder's graphics card.");
    return;
  }
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags =
      static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
  ComPtr<IDXGISurface> surface;
  // (A layer over the visualizer keeps how much of it each pixel covers, and is drawn from: flattened.)
  const D2D1_BITMAP_PROPERTIES1 as_target{
      .pixelFormat = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                       under_ ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE),
      .dpiX = kPlainDpi,
      .dpiY = kPlainDpi,
      .bitmapOptions = under_ ? D2D1_BITMAP_OPTIONS_TARGET : kTargetOnly,
      .colorContext = nullptr};
  if (device.CreateTexture2D(&description, nullptr, output_.GetAddressOf()) < 0 || output_.As(&surface) < 0 ||
      context_->CreateBitmapFromDxgiSurface(surface.Get(), &as_target, &target_) < 0) {
    target_.Reset();
    (void)fail("The cast picture could not be made on the encoder's graphics card.");
    return;
  }
  // (Read by shaders too: the visualizer drawn on it lights the band. None: not lit.)
  if (device.CreateShaderResourceView(output_.Get(), nullptr, output_view_.GetAddressOf()) < 0) {
    output_view_.Reset();
  }
  context_->SetTarget(target_.Get());
  context_->SetDpi(kPlainDpi, kPlainDpi);
  if (under_) {
    // (Letters shaded per color channel need to know what lies under them: here, nothing yet.)
    context_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  }
  if (layout_c_ != nullptr ? !layout_c_->prepare_text() : !painter_.prepare_text()) {
    target_.Reset();
    (void)fail("The cast picture's text could not be set up.");
  }
}

bool CastComposer::fail(std::string why) {
  problem_ = std::move(why);
  return false;
}

void CastComposer::set_cover(const layout::CoverPixels& cover) {
  if (context_ == nullptr) {
    return;
  }
  if (layout_c_ != nullptr) {
    layout_c_->set_cover(*context_.Get(), cover);
  } else {
    painter_.set_cover(*context_.Get(), cover);
  }
  whole_ = true;
}

void CastComposer::set_litany(const video::layout::Litany& litany) {
  if (layout_c_ != nullptr) {
    layout_c_->set_litany(litany);
    whole_ = true;
  }
}

bool CastComposer::retune(const layout::LayoutChoice& before, const layout::LayoutChoice& choice) {
  if (layout_c_ == nullptr || target_ == nullptr || !before.layout_c() || !choice.layout_c() ||
      !layout::in_place(layout::layout_parts(before, choice))) {
    return false;
  }
  D3D11_TEXTURE2D_DESC description{};
  output_->GetDesc(&description);
  place_ = visualiser_size(description.Width, description.Height, choice);
  const video::layout::Box area = video::layout::visualiser_area(choice.shape());
  area_ = D2D1::RectF(area.left, area.top, area.right, area.bottom);
  if (!layout_c_->retune(*context_.Get(), choice, scale_)) {
    return false;
  }
  whole_ = true;
  return true;
}

void CastComposer::set_band(const layout::BandPlan& plan) {
  if (layout_c_ != nullptr && context_ != nullptr) {
    layout_c_->set_band(*context_.Get(), plan);
    whole_ = true;
  }
}

void CastComposer::let_go_unused(std::chrono::steady_clock::time_point now) noexcept {
  if (layout_c_ != nullptr) {
    layout_c_->let_go_unused(now);
  }
}

CastComposer::~CastComposer() {
  let_go();
}

// The shared texture held goes back to the visualizer's ring.
void CastComposer::let_go() noexcept {
  if (held_ == nullptr) {
    return;
  }
  if (visual_ == held_->bitmap.Get()) {
    visual_ = nullptr;
  }
  held_->lock->ReleaseSync(kFree);
  held_ = nullptr;
}

// A slot of the ring, opened on this device (once), with Direct2D's view of it.
bool CastComposer::open(Opened& opened, std::size_t slot) {
  if (opened.texture != nullptr) {
    return true;
  }
  const life_stages::Timed timed(life_stages::Part::RingOpened, life_stages::Way::SetUp);
  ComPtr<IDXGISurface> surface;
  const D2D1_BITMAP_PROPERTIES1 properties{
      .pixelFormat = D2D1::PixelFormat(ring_->format, D2D1_ALPHA_MODE_IGNORE),
      .dpiX = kPlainDpi,
      .dpiY = kPlainDpi,
      .bitmapOptions = D2D1_BITMAP_OPTIONS_NONE,
      .colorContext = nullptr};
  opened.texture = video::texture_on(*device_.Get(), *ring_, slot);
  if (opened.texture == nullptr || opened.texture.As(&opened.lock) < 0 || opened.texture.As(&surface) < 0 ||
      context_->CreateBitmapFromDxgiSurface(surface.Get(), &properties, &opened.bitmap) < 0) {
    opened = {};
    return fail("The visualizer's picture could not be opened on the encoder's graphics card.");
  }
  // (Read by shaders too: it lights the band. None: not lit.)
  if (device_->CreateShaderResourceView(opened.texture.Get(), nullptr, opened.view.GetAddressOf()) < 0) {
    opened.view.Reset();
  }
  return true;
}

// Its own texture when the conversion sets it in, else the card where it was drawn (or the overlay's
// spectrum in its place).
layout::VisualLight CastComposer::visual_light(const ID2D1Bitmap1* visual, bool fold) const noexcept {
  const video::layout::Box place{.left = area_.left * scale_,
                                 .top = area_.top * scale_,
                                 .right = area_.right * scale_,
                                 .bottom = area_.bottom * scale_};
  if (under_) {
    // The whole picture: its part in the place the layout leaves it, read where it is on the card
    // or - laid under the layer here - in the picture made last.
    const std::array<float, 4> within{area_.left / layout::kCanvasWidth, area_.top / layout::kCanvasHeight,
                                      area_.right / layout::kCanvasWidth,
                                      area_.bottom / layout::kCanvasHeight};
    if (fold && held_ != nullptr) {
      return layout::VisualLight{.view = held_->view.Get(), .within = within, .place = place};
    }
    if (visual == nullptr || !flat_drawn_) {
      return {};
    }
    return layout::VisualLight{.view = flat_view_.Get(), .within = within, .place = place};
  }
  if (fold && held_ != nullptr) {
    return layout::VisualLight{.view = held_->view.Get(), .within = {0.0F, 0.0F, 1.0F, 1.0F}, .place = place};
  }
  if ((visual == nullptr && overlay_ == nullptr) || output_ == nullptr) {
    return {};
  }
  D3D11_TEXTURE2D_DESC card{};
  output_->GetDesc(&card);
  const auto across = static_cast<float>(card.Width);
  const auto down = static_cast<float>(card.Height);
  return layout::VisualLight{
      .view = output_view_.Get(),
      .within = {place.left / across, place.top / down, place.right / across, place.bottom / down},
      .place = place};
}

bool CastComposer::take_shared(const video::SharedPicture& picture) {
  if (picture.ring != ring_) {
    let_go();
    opened_ = {};
    ring_ = picture.ring;
  }
  Opened& opened = opened_.at(picture.slot);
  if (!open(opened, picture.slot)) {
    return false;
  }
  if (held_ == &opened) {
    return true;  // (held already: nothing newer can have been written into it)
  }
  // Being replaced by a newer one just then: the picture before stays, and the newer
  // one comes with the next frame.
  if (opened.lock->AcquireSync(kFilled, kNoWait) != S_OK) {
    return false;
  }
  let_go();
  held_ = &opened;
  visual_ = opened.bitmap.Get();
  return true;
}

ID2D1Bitmap1* CastComposer::uploaded_bitmap(const HostedFrame& picture) {
  constexpr UINT32 kBytesPerPixel = 4;
  const D2D1_SIZE_U size =
      D2D1::SizeU(static_cast<UINT32>(picture.width), static_cast<UINT32>(picture.height));
  if (uploaded_ != nullptr) {
    const D2D1_SIZE_U held = uploaded_->GetPixelSize();
    if (held.width != size.width || held.height != size.height) {
      uploaded_.Reset();
    }
  }
  if (uploaded_ == nullptr) {
    const D2D1_BITMAP_PROPERTIES1 properties{
        .pixelFormat = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        .dpiX = kPlainDpi,
        .dpiY = kPlainDpi,
        .bitmapOptions = D2D1_BITMAP_OPTIONS_NONE,
        .colorContext = nullptr};
    if (context_->CreateBitmap(size, nullptr, 0, &properties, &uploaded_) < 0) {
      (void)fail("The visualizer's picture could not be put on the encoder's graphics card.");
      return nullptr;
    }
    uploaded_number_ = 0;
  }
  if (uploaded_number_ != picture.number &&
      picture.pixels.size() >= static_cast<std::size_t>(size.width) * size.height) {
    (void)uploaded_->CopyFromMemory(nullptr, picture.pixels.data(), size.width * kBytesPerPixel);
    uploaded_number_ = picture.number;
  }
  return uploaded_.Get();
}

void CastComposer::take_wave(const HostedFrame* wave) {
  if (layout_c_ == nullptr) {
    return;
  }
  if (wave == nullptr || wave->number == 0 || wave->shared || wave->width <= 0 || wave->height <= 0) {
    wave_.Reset();
    wave_number_ = 0;
    layout_c_->set_wave(nullptr, std::nullopt);
    return;
  }
  if (wave->number != wave_number_) {
    constexpr UINT32 kBytesPerPixel = 4;
    const D2D1_SIZE_U size = D2D1::SizeU(static_cast<UINT32>(wave->width), static_cast<UINT32>(wave->height));
    if (wave_ != nullptr &&
        (wave_->GetPixelSize().width != size.width || wave_->GetPixelSize().height != size.height)) {
      wave_.Reset();
    }
    const D2D1_BITMAP_PROPERTIES1 properties{
        .pixelFormat = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        .dpiX = kPlainDpi,
        .dpiY = kPlainDpi,
        .bitmapOptions = D2D1_BITMAP_OPTIONS_NONE,
        .colorContext = nullptr};
    const std::size_t count = static_cast<std::size_t>(size.width) * size.height;
    const std::span<const std::uint32_t> pixels(wave->pixels);
    if ((wave_ == nullptr && context_->CreateBitmap(size, nullptr, 0, &properties, &wave_) < 0) ||
        pixels.size() < count) {
      wave_.Reset();
      layout_c_->set_wave(nullptr, std::nullopt);
      return;
    }
    // Made opaque: a captured picture's alpha says nothing (GDI leaves it 0), and the key that drops its
    // background reads it (the strip came out empty, 2026-12-17).
    constexpr std::uint32_t kOpaque = 0xFF000000U;
    wave_opaque_.resize(count);
    std::ranges::transform(pixels.first(count), wave_opaque_.begin(),
                           [](std::uint32_t pixel) { return pixel | kOpaque; });
    (void)wave_->CopyFromMemory(nullptr, wave_opaque_.data(), size.width * kBytesPerPixel);
    wave_number_ = wave->number;
    // Its background: the color most of its top row has (a waveform rarely reaches its top).
    std::uint32_t candidate = 0;
    std::uint32_t votes = 0;
    constexpr std::uint32_t kColour = 0xFFFFFFU;
    for (const std::uint32_t pixel : pixels.first(size.width)) {
      if (votes == 0) {
        candidate = pixel & kColour;
      }
      votes = (pixel & kColour) == candidate ? votes + 1 : votes - 1;
    }
    wave_key_ = candidate;
  }
  layout_c_->set_wave(wave_.Get(), layout_c_->wave_drops() ? std::optional(wave_key_) : std::nullopt);
}

// A new picture of the visualizer's is taken; otherwise (the layout alone changed) the one
// taken last is drawn again.
void CastComposer::take_new(const HostedFrame& picture) {
  if (picture.number == 0 || picture.number == taken_number_) {
    return;
  }
  if (picture.shared) {
    if (take_shared(*picture.shared)) {
      taken_number_ = picture.number;
    }
  } else if (ID2D1Bitmap1* uploaded = uploaded_bitmap(picture); uploaded != nullptr) {
    let_go();  // (pictures come from memory now)
    visual_ = uploaded;
    taken_number_ = picture.number;
  }
}

void CastComposer::paint_parts(const Changed& changed, const layout::NowPlaying& now,
                               const std::function<void(D2D1_RECT_F)>& visualiser) {
  if (changed.visualiser) {
    paint_part(layout::Painter::Part::Visualiser, now, visualiser);
  }
  if (changed.times) {
    paint_part(layout::Painter::Part::Times, now, visualiser);
  }
  if (changed.bar) {
    paint_part(layout::Painter::Part::Bar, now, visualiser);
  }
  if (changed.band) {
    paint_part(layout::Painter::Part::Band, now, visualiser);
  }
}

int CastComposer::bar_pixels(const layout::NowPlaying& now) const noexcept {
  return layout_c_ != nullptr ? layout_c_->bar_pixels(now, scale_) : layout::Painter::bar_pixels(now, scale_);
}

void CastComposer::paint_whole(const layout::NowPlaying& now,
                               const std::function<void(D2D1_RECT_F)>& visualiser) {
  if (layout_c_ != nullptr) {
    layout_c_->paint(*context_.Get(), now, visualiser);
  } else {
    painter_.paint(*context_.Get(), now, visualiser, true);
  }
}

void CastComposer::paint_part(layout::Painter::Part part, const layout::NowPlaying& now,
                              const std::function<void(D2D1_RECT_F)>& visualiser) {
  if (layout_c_ != nullptr) {
    layout_c_->paint_part(*context_.Get(), scale_, part, now, visualiser);
  } else {
    painter_.paint_part(*context_.Get(), scale_, part, now, visualiser);
  }
}

bool CastComposer::band_for(const ID2D1Bitmap1* visual, bool fold, bool new_visual) {
  if (layout_c_ == nullptr) {
    return false;
  }
  layout_c_->set_visual_light(visual_light(visual, fold));
  return layout_c_->moving() || (new_visual && layout_c_->lit_by_visual());
}

void CastComposer::draw_visual(ID2D1Bitmap1* visual, bool fold, D2D1_RECT_F area) {
  fold = fold || under_;  // (the whole picture, under the layout: never drawn into it)
  if (visual != nullptr && !fold) {
    // Drawn smaller than its place (draw_scale.h): scaled up as the conversion does.
    const D2D1_SIZE_U pixels = visual->GetPixelSize();
    const bool scaled =
        std::cmp_not_equal(pixels.width, place_.cx) || std::cmp_not_equal(pixels.height, place_.cy);
    context_->DrawBitmap(visual, area, 1.0F,
                         scaled ? D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC : D2D1_INTERPOLATION_MODE_LINEAR,
                         nullptr);
  }
  if (overlay_ != nullptr) {
    overlay_->paint(*context_.Get(), area, visual != nullptr && !fold);
  }
}

ID3D11Texture2D* CastComposer::compose(const layout::NowPlaying& now, const HostedFrame& picture,
                                       const HostedFrame* wave) {
  if (!ready()) {
    return nullptr;
  }
  using Clock = std::chrono::steady_clock;
  const auto micros = [](Clock::time_point from, Clock::time_point to) {
    return static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(to - from).count());
  };
  const Clock::time_point started = Clock::now();
  drew_ = false;
  take_new(picture);
  take_wave(wave);
  ID2D1Bitmap1* visual = visual_;
  const bool overlay_changed = overlay_ != nullptr && overlay_->changed();
  const bool new_visual = visual != drawn_visual_ || taken_number_ != drawn_number_ || overlay_changed;
  // The shared picture held on the card is set in by the conversion, not drawn here.
  const bool fold = fold_ && visual != nullptr && held_ != nullptr && visual == held_->bitmap.Get();
  folded_ = fold;
  const bool band = band_for(visual, fold, new_visual);
  const Clock::time_point acquired = Clock::now();
  const std::function<void(D2D1_RECT_F)> visualiser = [this, visual, fold](D2D1_RECT_F area) {
    draw_visual(visual, fold, area);
  };
  // Only what changed is drawn again: the text, the cover and the colours are drawn
  // once per change, the visualizer's place per picture, the times per second, the bar
  // when its filled part grows by a pixel.
  const std::uint32_t accent = layout_c_ != nullptr ? layout_c_->accent() : as_rgb(layout_accent());
  const int bar = bar_pixels(now);
  const bool whole =
      whole_ || now.lines != drawn_lines_ || now.playing != drawn_playing_ || accent != drawn_accent_;
  const bool times = now.elapsed != drawn_elapsed_ || now.total != drawn_total_;
  const bool bar_moved = bar != drawn_bar_ || wave_number_ != drawn_wave_;
  // The visualizer's place drawn again: for its new picture - or, the layout a layer over it, for the
  // overlay's alone.
  const bool place_changed = under_ ? overlay_changed : new_visual && !fold;
  drawn_visual_ = visual;
  drawn_number_ = taken_number_;
  if (!whole && !times && !bar_moved && !band && !place_changed) {
    // Nothing of the layout changed: Direct2D is not asked to do anything.
    timing_ = Timing{.acquire_us = micros(started, acquired), .paint_us = 0, .end_draw_us = 0};
    return under_ && !fold ? flattened(visual, new_visual) : output_.Get();
  }
  drew_ = true;
  context_->BeginDraw();
  context_->SetTransform(D2D1::Matrix3x2F::Scale(scale_, scale_));
  if (whole) {
    paint_whole(now, visualiser);
  } else {
    // (The times drawn again over cases that overhang the band into their box: it again after them.)
    const bool under_times = times && layout_c_ != nullptr && layout_c_->band_reaches_times();
    paint_parts(
        Changed{.visualiser = place_changed, .times = times, .bar = bar_moved, .band = band || under_times},
        now, visualiser);
  }
  whole_ = false;
  drawn_lines_ = now.lines;
  drawn_playing_ = now.playing;
  drawn_accent_ = accent;
  drawn_elapsed_ = now.elapsed;
  drawn_total_ = now.total;
  drawn_bar_ = bar;
  drawn_wave_ = wave_number_;
  const Clock::time_point painted = Clock::now();
  const HRESULT drawn = context_->EndDraw();
  timing_ = Timing{.acquire_us = micros(started, acquired),
                   .paint_us = micros(acquired, painted),
                   .end_draw_us = micros(painted, Clock::now())};
  if (drawn < 0) {
    whole_ = true;  // what the picture holds is not known any more
    (void)fail("The cast picture could not be drawn.");
    return nullptr;
  }
  return under_ && !fold ? flattened(visual, true) : output_.Get();
}

bool CastComposer::ready_flat() {
  if (flat_target_ != nullptr) {
    return true;
  }
  D3D11_TEXTURE2D_DESC description{};
  output_->GetDesc(&description);
  ComPtr<IDXGISurface> surface;
  const D2D1_BITMAP_PROPERTIES1 as_target{
      .pixelFormat = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
      .dpiX = kPlainDpi,
      .dpiY = kPlainDpi,
      .bitmapOptions = kTargetOnly,
      .colorContext = nullptr};
  if (device_->CreateTexture2D(&description, nullptr, flat_.GetAddressOf()) < 0 || flat_.As(&surface) < 0 ||
      context_->CreateBitmapFromDxgiSurface(surface.Get(), &as_target, &flat_target_) < 0) {
    flat_.Reset();
    flat_target_.Reset();
    return fail("The cast picture could not be made on the encoder's graphics card.");
  }
  // (Read by shaders too: the visualizer in it lights the band. None: not lit.)
  if (device_->CreateShaderResourceView(flat_.Get(), nullptr, flat_view_.GetAddressOf()) < 0) {
    flat_view_.Reset();
  }
  return true;
}

ID3D11Texture2D* CastComposer::flattened(ID2D1Bitmap1* visual, bool changed) {
  constexpr std::uint32_t kBackground = 0x0E0F13;  // (the layouts' own, with no visualizer to show)
  if (!ready_flat()) {
    return nullptr;
  }
  if (!changed && flat_drawn_) {
    return flat_.Get();
  }
  using Clock = std::chrono::steady_clock;
  const Clock::time_point began = Clock::now();
  const D2D1_SIZE_U size = target_->GetPixelSize();
  const D2D1_RECT_F whole =
      D2D1::RectF(0.0F, 0.0F, static_cast<float>(size.width), static_cast<float>(size.height));
  context_->SetTarget(flat_target_.Get());
  context_->BeginDraw();
  context_->SetTransform(D2D1::Matrix3x2F::Identity());
  if (visual != nullptr) {
    // Drawn smaller than the picture (draw_scale.h): scaled up as the conversion does.
    const D2D1_SIZE_U pixels = visual->GetPixelSize();
    const bool scaled = pixels.width != size.width || pixels.height != size.height;
    context_->DrawBitmap(visual, whole, 1.0F,
                         scaled ? D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC : D2D1_INTERPOLATION_MODE_LINEAR,
                         nullptr);
  } else {
    context_->Clear(D2D1::ColorF(kBackground));
  }
  context_->DrawBitmap(target_.Get(), whole, 1.0F, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, nullptr);
  const HRESULT drawn = context_->EndDraw();
  context_->SetTarget(target_.Get());
  timing_.end_draw_us += static_cast<std::uint32_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - began).count());
  drew_ = true;
  if (drawn < 0) {
    flat_drawn_ = false;
    (void)fail("The cast picture could not be drawn.");
    return nullptr;
  }
  flat_drawn_ = true;
  return flat_.Get();
}

CastComposer::BandCard CastComposer::take_band_card() {
  if (layout_c_ == nullptr) {
    return BandCard{};
  }
  std::string_view every_picture;
  if (layout_c_->moving()) {
    every_picture = "Motion";
  } else if (layout_c_->lit_by_visual()) {
    every_picture = "Visualizer light, Always";
  }
  return BandCard{.sample = layout_c_->take_band_sample(),
                  .shadows = layout_c_->shadow_state(),
                  .text_reused = layout_c_->take_text_reused(),
                  .every_picture = every_picture};
}

void CastComposer::set_frame_interval(std::uint32_t micros) {
  if (layout_c_ != nullptr) {
    layout_c_->set_frame_interval(micros);
  }
}

}  // namespace foc
