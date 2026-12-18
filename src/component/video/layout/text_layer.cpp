#include "text_layer.h"

#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <d2d1effects.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <span>
#include <tuple>

#include "core/video/layout/band_grid.h"
#include "core/video/layout/text_ground.h"
#include "core/video/layout/text_look.h"

namespace foc::layout {
namespace {

using Microsoft::WRL::ComPtr;
using video::layout::Box;
using video::layout::Frost;
using video::layout::kBadgePart;
using video::layout::kFrostBlurs;
using video::layout::LetterShape;
using video::layout::TextColours;
using video::layout::TextEdge;

// The ground copied this far round the cards (DIPs): as far as a frost or an edge reaches, and its
// blur reads.
constexpr float kDrawReach = 64.0F;
// The planes this far round them: where the finding measures the ground (text_ground.cpp: 10).
constexpr float kSolveReach = 12.0F;
constexpr std::size_t kCells = kFrostBlurs.size();
constexpr std::uint32_t kWhite = 0xFFFFFF;
constexpr float kChannelMost = 255.0F;
constexpr unsigned kRedShift = 16;
constexpr unsigned kGreenShift = 8;
constexpr std::uint32_t kChannel = 0xFF;
constexpr float kFar = 1.0e9F;

float channel(std::uint32_t colour, unsigned shift) noexcept {
  return static_cast<float>((colour >> shift) & kChannel) / kChannelMost;
}

bool frosted(Frost frost) noexcept {
  return frost == Frost::Hug || frost == Frost::Card || frost == Frost::Soft;
}

// How far the letters' edge reaches past their cards (DIPs): moved, grown and blurred (three sigmas: past
// that a Gaussian adds under a hundredth).
float edge_reach(TextEdge edge) noexcept {
  const video::layout::LetterShape shape = video::layout::edge_shape(edge);
  if (shape.opacity <= 0.0F) {
    return 0.0F;
  }
  constexpr float kSigmas = 3.0F;
  constexpr float kRounding = 1.0F;
  return std::max(std::fabs(shape.dx), std::fabs(shape.dy)) + static_cast<float>(shape.grow) +
         (kSigmas * shape.sigma) + kRounding;
}

// The box round all of the parts' cards, `reach` wider each way.
Box around(std::span<const TextLayer::Part> parts, float reach) noexcept {
  Box box{.left = kFar, .top = kFar, .right = -kFar, .bottom = -kFar};
  for (const TextLayer::Part& part : parts) {
    box.left = std::min(box.left, part.card.left);
    box.top = std::min(box.top, part.card.top);
    box.right = std::max(box.right, part.card.right);
    box.bottom = std::max(box.bottom, part.card.bottom);
  }
  return Box{.left = box.left - reach,
             .top = box.top - reach,
             .right = box.right + reach,
             .bottom = box.bottom + reach};
}

// A quick hash of `bytes` into `hash` (a word at a time): what was read back, to know it again.
std::uint64_t mixed(std::uint64_t hash, std::span<const std::byte> bytes) noexcept {
  constexpr std::uint64_t kMultiplier = 0x9E3779B97F4A7C15ULL;
  constexpr unsigned kFold = 29;
  std::size_t at = 0;
  for (; at + sizeof(std::uint64_t) <= bytes.size(); at += sizeof(std::uint64_t)) {
    std::uint64_t word = 0;
    std::memcpy(&word, bytes.subspan(at).data(), sizeof(word));
    hash = (hash ^ word) * kMultiplier;
    hash ^= hash >> kFold;
  }
  for (; at < bytes.size(); ++at) {
    hash = (hash ^ static_cast<std::uint64_t>(bytes[at])) * kMultiplier;
  }
  return hash;
}

// The parts' text and places: which text a finding is for.
std::uint64_t text_key(std::span<const TextLayer::Part> parts) noexcept {
  std::uint64_t hash = 0;
  for (const TextLayer::Part& part : parts) {
    const std::array<std::uintptr_t, 4> facts{std::bit_cast<std::uintptr_t>(part.layout),
                                              std::bit_cast<std::uint32_t>(part.origin.x),
                                              std::bit_cast<std::uint32_t>(part.origin.y), part.line};
    hash = mixed(hash, std::as_bytes(std::span(facts)));
  }
  return hash;
}

bool made(ID2D1DeviceContext& canvas, ComPtr<ID2D1Effect>& slot, REFCLSID kind) {
  return slot != nullptr || canvas.CreateEffect(kind, &slot) >= 0;
}

ComPtr<ID2D1Image> output_of(const ID2D1Effect& effect) {
  ComPtr<ID2D1Image> image;
  effect.GetOutput(&image);
  return image;
}

// Color matrices (on straight color; rows: red, green, blue, alpha in, then the constant; columns:
// out): alpha times `gain`; any color made `colour` at `opacity`; the color moved `dim` of the way
// to `tint`.
D2D1_MATRIX_5X4_F gain_matrix(float gain) noexcept {
  return D2D1::Matrix5x4F(1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F,
                          0.0F, gain, 0.0F, 0.0F, 0.0F, 0.0F);
}

D2D1_MATRIX_5X4_F colour_matrix(std::uint32_t colour, float opacity) noexcept {
  return D2D1::Matrix5x4F(0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F,
                          0.0F, opacity, channel(colour, kRedShift), channel(colour, kGreenShift),
                          channel(colour, 0), 0.0F);
}

D2D1_MATRIX_5X4_F dim_matrix(std::uint32_t tint, float dim) noexcept {
  const float keep = 1.0F - dim;
  return D2D1::Matrix5x4F(keep, 0.0F, 0.0F, 0.0F, 0.0F, keep, 0.0F, 0.0F, 0.0F, 0.0F, keep, 0.0F, 0.0F, 0.0F,
                          0.0F, 1.0F, channel(tint, kRedShift) * dim, channel(tint, kGreenShift) * dim,
                          channel(tint, 0) * dim, 0.0F);
}

D2D1_ROUNDED_RECT rounded(const Box& box, float radius) noexcept {
  return D2D1::RoundedRect(D2D1::RectF(box.left, box.top, box.right, box.bottom), radius, radius);
}

// A part's frost shape: its pill (a badge), its card, or its card grown for the soft one.
D2D1_ROUNDED_RECT shape_of(const TextLayer::Part& part, Frost frost) noexcept {
  if (part.line == kBadgePart) {
    return rounded(part.card, TextLayer::kBadgeRadius);
  }
  const float radius = std::min(video::layout::kCardRadius, part.card.height() / 2.0F);
  if (frost == Frost::Soft) {
    constexpr float kGrow = video::layout::kSoftCardGrow;
    return rounded(Box{.left = part.card.left - kGrow,
                       .top = part.card.top - kGrow,
                       .right = part.card.right + kGrow,
                       .bottom = part.card.bottom + kGrow},
                   radius + kGrow);
  }
  return rounded(part.card, radius);
}

// What `draw` draws, into a command list of its own (the canvas's target and transform kept).
template <typename Draw>
ComPtr<ID2D1CommandList> recorded(ID2D1DeviceContext& canvas, const D2D1_MATRIX_3X2_F& transform, Draw draw) {
  ComPtr<ID2D1CommandList> list;
  if (canvas.CreateCommandList(&list) < 0) {
    return list;
  }
  ComPtr<ID2D1Image> target;
  canvas.GetTarget(&target);
  D2D1_MATRIX_3X2_F kept{};
  canvas.GetTransform(&kept);
  canvas.SetTarget(list.Get());
  canvas.SetTransform(transform);
  draw();
  canvas.SetTarget(target.Get());
  canvas.SetTransform(kept);
  if (list->Close() < 0) {
    list.Reset();
  }
  return list;
}

}  // namespace

void TextLayer::forget_target() noexcept {
  known_ = false;
  pending_ = {};
  found_text_ = 0;
  news_ = false;
  found_hash_ = 0;
  found_parts_ = 0;
  recorded_ = false;
  broken_ = false;
  white_.Reset();
  ground_.Reset();
  ground_size_ = {};
  planes_.Reset();
  alphas_.Reset();
  planes_read_.Reset();
  alphas_read_.Reset();
  plane_width_ = 0;
  plane_height_ = 0;
  plane_letters_.Reset();
  for (Effect& blur : blurs_) {
    blur.Reset();
  }
  plane_grow_.Reset();
  plane_blur_.Reset();
  plane_gain_.Reset();
  plane_colour_.Reset();
  parts_ = {};
}

TextLayer::Image TextLayer::letter_shape(ID2D1DeviceContext& canvas, ID2D1Image* letters,
                                         const LetterShape& shape, float scale, std::uint32_t colour,
                                         float opacity, Effect& grow, Effect& blur, Effect& gain,
                                         Effect* colouring) {
  Image image(letters);
  const auto through = [&canvas, &image](Effect& slot, REFCLSID kind) {
    if (!made(canvas, slot, kind)) {
      return false;
    }
    slot->SetInput(0, image.Get());
    image = output_of(*slot.Get());
    return true;
  };
  if (shape.grow > 0) {
    if (!through(grow, CLSID_D2D1Morphology)) {
      return {};
    }
    // (The kernel's width: the pixels grown each way, both ways, and the pixel itself.)
    const auto across = static_cast<UINT32>((2 * std::lround(static_cast<float>(shape.grow) * scale)) + 1);
    (void)grow->SetValue(D2D1_MORPHOLOGY_PROP_MODE, D2D1_MORPHOLOGY_MODE_DILATE);
    (void)grow->SetValue(D2D1_MORPHOLOGY_PROP_WIDTH, across);
    (void)grow->SetValue(D2D1_MORPHOLOGY_PROP_HEIGHT, across);
  }
  if (shape.sigma > 0.0F) {
    if (!through(blur, CLSID_D2D1GaussianBlur)) {
      return {};
    }
    (void)blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, shape.sigma * scale);
  }
  if (shape.gain != 1.0F) {
    if (!through(gain, CLSID_D2D1ColorMatrix)) {
      return {};
    }
    (void)gain->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, gain_matrix(shape.gain));
    (void)gain->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, TRUE);
  }
  if (colouring != nullptr) {
    if (!through(*colouring, CLSID_D2D1ColorMatrix)) {
      return {};
    }
    (void)(*colouring)->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, colour_matrix(colour, opacity));
    (void)(*colouring)->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, TRUE);
  }
  return image;
}

bool TextLayer::copy_ground(ID2D1DeviceContext& canvas, ID2D1Bitmap1& target, const D2D1_RECT_U& region) {
  const D2D1_SIZE_U size = D2D1::SizeU(region.right - region.left, region.bottom - region.top);
  // (Its size exactly, made again when the text's place changes: a blur reads nothing but this
  // picture's ground.)
  if (ground_ == nullptr || ground_size_.width != size.width || ground_size_.height != size.height) {
    ground_.Reset();
    ground_size_ = {};
    const D2D1_BITMAP_PROPERTIES1 properties =
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, target.GetPixelFormat());
    if (canvas.CreateBitmap(size, nullptr, 0, &properties, &ground_) < 0) {
      return false;
    }
    ground_size_ = size;
  }
  (void)canvas.Flush();
  const D2D1_POINT_2U at = D2D1::Point2U(0, 0);
  return ground_->CopyFromBitmap(&at, &target, &region) >= 0;
}

bool TextLayer::record(ID2D1DeviceContext& canvas, float scale, std::span<const Part> parts) {
  if (white_ == nullptr && canvas.CreateSolidColorBrush(D2D1::ColorF(kWhite), &white_) < 0) {
    return false;
  }
  // (In the ground's pixels: the copy's top left at 0, 0.)
  const D2D1_MATRIX_3X2_F into =
      D2D1::Matrix3x2F::Scale(scale, scale) *
      D2D1::Matrix3x2F::Translation(-static_cast<float>(origin_.x), -static_cast<float>(origin_.y));
  for (std::size_t at = 0; at < parts.size(); ++at) {
    const Part& part = parts[at];
    PartEffects& effects = parts_.at(at);
    effects.letters = recorded(canvas, into, [&] {
      canvas.DrawTextLayout(part.origin, part.layout, white_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    });
    const D2D1_ROUNDED_RECT shape = shape_of(part, look_.frost);
    effects.shape = recorded(canvas, into, [&] { canvas.FillRoundedRectangle(shape, white_.Get()); });
    if (effects.letters == nullptr || effects.shape == nullptr) {
      return false;
    }
  }
  return true;
}

bool TextLayer::fit_planes(ID2D1DeviceContext& canvas, std::uint32_t width, std::uint32_t height) {
  if (planes_ != nullptr && width <= plane_width_ && height <= plane_height_) {
    return true;
  }
  plane_width_ = std::max(width, plane_width_);
  plane_height_ = std::max(height, plane_height_);
  planes_.Reset();
  alphas_.Reset();
  planes_read_.Reset();
  alphas_read_.Reset();
  const D2D1_PIXEL_FORMAT colours =
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
  const D2D1_PIXEL_FORMAT alphas = D2D1::PixelFormat(DXGI_FORMAT_A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
  const D2D1_SIZE_U colour_size =
      D2D1::SizeU(plane_width_, plane_height_ * static_cast<std::uint32_t>(kCells));
  const D2D1_SIZE_U alpha_size = D2D1::SizeU(plane_width_, plane_height_ * 2);
  const D2D1_BITMAP_PROPERTIES1 colour_target = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, colours);
  const D2D1_BITMAP_PROPERTIES1 alpha_target = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, alphas);
  // Read by the CPU and never drawn (copied into, then mapped): the pair Direct2D asks of such a bitmap,
  // made from its bits - the analyzer's enum check takes a pair of flags for a value out of range.
  constexpr std::uint32_t kReadable = static_cast<std::uint32_t>(D2D1_BITMAP_OPTIONS_CPU_READ) |
                                      static_cast<std::uint32_t>(D2D1_BITMAP_OPTIONS_CANNOT_DRAW);
  const D2D1_BITMAP_PROPERTIES1 colour_read =
      D2D1::BitmapProperties1(std::bit_cast<D2D1_BITMAP_OPTIONS>(kReadable), colours);
  const D2D1_BITMAP_PROPERTIES1 alpha_read =
      D2D1::BitmapProperties1(std::bit_cast<D2D1_BITMAP_OPTIONS>(kReadable), alphas);
  if (canvas.CreateBitmap(colour_size, nullptr, 0, &colour_target, &planes_) < 0 ||
      canvas.CreateBitmap(alpha_size, nullptr, 0, &alpha_target, &alphas_) < 0 ||
      canvas.CreateBitmap(colour_size, nullptr, 0, &colour_read, &planes_read_) < 0 ||
      canvas.CreateBitmap(alpha_size, nullptr, 0, &alpha_read, &alphas_read_) < 0) {
    planes_.Reset();
    plane_width_ = 0;
    plane_height_ = 0;
    return false;
  }
  return true;
}

TextLayer::Image TextLayer::frost_source(ID2D1DeviceContext& canvas, std::size_t blur, float scale) {
  if (blur == 0) {
    return ground_;
  }
  Effect& effect = blurs_.at(blur);
  if (!made(canvas, effect, CLSID_D2D1GaussianBlur)) {
    return {};
  }
  effect->SetInput(0, ground_.Get());
  (void)effect->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, kFrostBlurs.at(blur) * scale);
  (void)effect->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
  return output_of(*effect.Get());
}

TextLayer::Image TextLayer::frost_mask(ID2D1DeviceContext& canvas, std::size_t at, bool badge, float scale) {
  PartEffects& effects = parts_.at(at);
  if (badge || look_.frost == Frost::Card) {
    return effects.shape;
  }
  if (look_.frost == Frost::Soft) {
    constexpr LetterShape kSoft{
        .sigma = video::layout::kSoftCardSigma, .gain = video::layout::kSoftCardGain, .opacity = 1.0F};
    return letter_shape(canvas, effects.shape.Get(), kSoft, scale, kWhite, 1.0F, effects.mask_grow,
                        effects.mask_blur, effects.mask_gain, nullptr);
  }
  return letter_shape(canvas, effects.letters.Get(), video::layout::kHugMask, scale, kWhite, 1.0F,
                      effects.mask_grow, effects.mask_blur, effects.mask_gain, nullptr);
}

void TextLayer::draw_planes(ID2D1DeviceContext& canvas, float scale, std::span<const Part> parts,
                            const Box& solve, std::uint32_t width, std::uint32_t height) {
  // The ground, and blurred by each step: a cell each, at 1080p scale. (Drawn over a cleared
  // plane: a copying draw is unbounded, it would clear the cells before it.)
  canvas.SetTarget(planes_.Get());
  canvas.SetTransform(D2D1::Matrix3x2F::Identity());
  canvas.Clear(D2D1::ColorF(0, 1.0F));
  const float off_x = (solve.left * scale) - static_cast<float>(origin_.x);
  const float off_y = (solve.top * scale) - static_cast<float>(origin_.y);
  const D2D1_RECT_F source = D2D1::RectF(off_x, off_y, off_x + (static_cast<float>(width) * scale),
                                         off_y + (static_cast<float>(height) * scale));
  for (std::size_t cell = 0; cell < kCells; ++cell) {
    const Image image = frost_source(canvas, cell, scale);
    if (image == nullptr) {
      continue;
    }
    // (The source's top left is drawn at 0, 0, then scaled to 1080p and moved to its cell.)
    canvas.SetTransform(D2D1::Matrix3x2F::Scale(1.0F / scale, 1.0F / scale) *
                        D2D1::Matrix3x2F::Translation(0.0F, static_cast<float>(cell * plane_height_)));
    canvas.DrawImage(image.Get(), nullptr, &source, D2D1_INTERPOLATION_MODE_LINEAR,
                     D2D1_COMPOSITE_MODE_SOURCE_OVER);
  }
  // Every part's letters, then their edge, as alpha.
  canvas.SetTarget(alphas_.Get());
  canvas.SetTransform(D2D1::Matrix3x2F::Identity());
  canvas.Clear(D2D1::ColorF(0, 0.0F));
  const D2D1_MATRIX_3X2_F onto = D2D1::Matrix3x2F::Translation(-solve.left, -solve.top);
  canvas.SetTransform(onto);
  for (const Part& part : parts) {
    canvas.DrawTextLayout(part.origin, part.layout, white_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
  }
  const LetterShape edge = video::layout::edge_shape(look_.edge);
  if (edge.opacity <= 0.0F) {
    return;
  }
  plane_letters_ = recorded(canvas, onto, [&] {
    for (const Part& part : parts) {
      canvas.DrawTextLayout(part.origin, part.layout, white_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
  });
  const Image shaped = plane_letters_ == nullptr
                           ? nullptr
                           : letter_shape(canvas, plane_letters_.Get(), edge, 1.0F, kWhite, edge.opacity,
                                          plane_grow_, plane_blur_, plane_gain_, &plane_colour_);
  if (shaped != nullptr) {
    const auto below = static_cast<float>(plane_height_);
    canvas.SetTransform(D2D1::Matrix3x2F::Identity());
    canvas.PushAxisAlignedClip(
        D2D1::RectF(0.0F, below, static_cast<float>(width), below + static_cast<float>(height)),
        D2D1_ANTIALIAS_MODE_ALIASED);
    canvas.DrawImage(shaped.Get(), D2D1::Point2F(edge.dx, below + edge.dy));
    canvas.PopAxisAlignedClip();
  }
}

void TextLayer::find_frost(ID2D1DeviceContext& canvas, float scale, std::span<const Part> parts) {
  const Clock::time_point started = Clock::now();
  // The planes' part of the canvas: round the cards, inside the ground copied (DIPs, whole).
  const Box cards = around(parts, kSolveReach);
  const Box copied{.left = static_cast<float>(origin_.x) / scale,
                   .top = static_cast<float>(origin_.y) / scale,
                   .right = static_cast<float>(origin_.x + ground_size_.width) / scale,
                   .bottom = static_cast<float>(origin_.y + ground_size_.height) / scale};
  const Box solve{.left = std::ceil(std::max(cards.left, copied.left)),
                  .top = std::ceil(std::max(cards.top, copied.top)),
                  .right = std::floor(std::min(cards.right, copied.right)),
                  .bottom = std::floor(std::min(cards.bottom, copied.bottom))};
  if (solve.right <= solve.left || solve.bottom <= solve.top) {
    return;
  }
  const auto width = static_cast<std::uint32_t>(solve.width());
  const auto height = static_cast<std::uint32_t>(solve.height());
  if (!fit_planes(canvas, width, height)) {
    broken_ = true;
    return;
  }
  ComPtr<ID2D1Image> target;
  canvas.GetTarget(&target);
  D2D1_MATRIX_3X2_F kept{};
  canvas.GetTransform(&kept);
  const D2D1_TEXT_ANTIALIAS_MODE antialias = canvas.GetTextAntialiasMode();
  canvas.SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  draw_planes(canvas, scale, parts, solve, width, height);
  canvas.SetTextAntialiasMode(antialias);
  canvas.SetTarget(target.Get());
  canvas.SetTransform(kept);
  // Copied for the CPU now, read a few pictures later: by then the card has done it, so the picture
  // thread never waits for the card (waiting cost 13-18 ms per change at 2160p, 2026-12-17). (What was
  // drawn so far handed to the card first: the planes as drawn from this paint's ground.)
  (void)canvas.Flush();
  if (planes_read_->CopyFromBitmap(nullptr, planes_.Get(), nullptr) < 0 ||
      alphas_read_->CopyFromBitmap(nullptr, alphas_.Get(), nullptr) < 0) {
    broken_ = true;
    return;
  }
  pending_.parts = parts.size();
  for (std::size_t at = 0; at < parts.size(); ++at) {
    const Box& card = parts[at].card;
    pending_.weighed.at(at) = video::layout::TextPart{
        .card = video::layout::PixelBox{.left = static_cast<int>(std::lround(card.left - solve.left)),
                                        .top = static_cast<int>(std::lround(card.top - solve.top)),
                                        .right = static_cast<int>(std::lround(card.right - solve.left)),
                                        .bottom = static_cast<int>(std::lround(card.bottom - solve.top))},
        .line = parts[at].line};
  }
  pending_.width = width;
  pending_.height = height;
  pending_.text = text_key(parts);
  pending_.started = started;
  pending_.drawn = Clock::now() - started;
  pending_.paints = 0;
  pending_.waiting = true;
}

void TextLayer::take_frost() {
  pending_.waiting = false;
  const Clock::time_point mapping = Clock::now();
  D2D1_MAPPED_RECT colours{};
  D2D1_MAPPED_RECT alphas{};
  if (planes_read_ == nullptr || alphas_read_ == nullptr ||
      planes_read_->Map(D2D1_MAP_OPTIONS_READ, &colours) < 0) {
    broken_ = true;
    return;
  }
  if (alphas_read_->Map(D2D1_MAP_OPTIONS_READ, &alphas) < 0) {
    (void)planes_read_->Unmap();
    broken_ = true;
    return;
  }
  const Clock::time_point read = Clock::now();
  const std::uint32_t width = pending_.width;
  const std::uint32_t height = pending_.height;
  const std::size_t count = pending_.parts;
  const std::size_t colour_row = colours.pitch;
  const std::size_t alpha_row = alphas.pitch;
  // Copied out once, in order, and let go: the mapped memory is slow to read (weighing it there took
  // 8-15 ms at 2160p, 2026-12-17), our copy is not.
  const std::size_t colour_size = colour_row * plane_height_ * kCells;
  const std::size_t alpha_size = alpha_row * plane_height_ * 2;
  if (read_copy_.size() < colour_size + alpha_size) {
    read_copy_.resize(colour_size + alpha_size);
  }
  const std::span<std::uint8_t> copy = std::span<std::uint8_t>(read_copy_).first(colour_size + alpha_size);
  std::memcpy(copy.data(), colours.bits, colour_size);
  std::memcpy(copy.subspan(colour_size).data(), alphas.bits, alpha_size);
  (void)planes_read_->Unmap();
  (void)alphas_read_->Unmap();
  const Clock::time_point copied = Clock::now();
  const std::span<const std::byte> colour_bytes = std::as_bytes(copy.first(colour_size));
  const std::span<const std::uint8_t> alpha_bytes = copy.subspan(colour_size, alpha_size);
  video::layout::GroundPlanes planes{
      .grounds = {},
      .letters = alpha_bytes.first(alpha_row * height),
      .edge = alpha_bytes.subspan(alpha_row * plane_height_, alpha_row * height),
      .width = width,
      .height = height,
      .ground_stride = colours.pitch,
      .alpha_stride = alphas.pitch};
  for (std::size_t cell = 0; cell < kCells; ++cell) {
    planes.grounds.at(cell) = colour_bytes.subspan(colour_row * plane_height_ * cell, colour_row * height);
  }
  const std::span<const video::layout::TextPart> weighed = std::span(pending_.weighed).first(count);
  // The same ground, letters and places as the last finding (a whole paint again, for a change
  // elsewhere): the same frost.
  std::array<std::int32_t, video::layout::kMostParts * 5> places{};
  for (std::size_t at = 0; at < count; ++at) {
    const video::layout::TextPart& part = weighed[at];
    const std::array<std::int32_t, 5> place{part.card.left, part.card.top, part.card.right, part.card.bottom,
                                            part.line};
    std::ranges::copy(place, places.begin() + static_cast<std::ptrdiff_t>(at * place.size()));
  }
  std::uint64_t hash = mixed(0, std::as_bytes(std::span(places)));
  for (std::uint32_t row = 0; row < height; ++row) {
    hash = mixed(hash, planes.grounds.at(0).subspan(colour_row * row, std::size_t{width} * 4));
    hash = mixed(hash, std::as_bytes(planes.letters.subspan(alpha_row * row, width)));
  }
  const bool again = hash == found_hash_ && found_parts_ == count;
  const bool afresh = !again && showing_ == video::layout::TextColour::Auto;
  if (!again) {
    const video::layout::GroundAsk ask{.colour = look_.colour,
                                       .edge = look_.edge,
                                       .contrast = look_.contrast,
                                       .frost = frosted(look_.frost),
                                       .showing = showing_};
    found_ = video::layout::choose_ground(planes, weighed, ask, scratch_);
    showing_ = found_.black ? video::layout::TextColour::Black : video::layout::TextColour::White;
    found_hash_ = hash;
    found_parts_ = count;
  }
  known_ = true;
  found_text_ = pending_.text;
  news_ = true;
  finding_ = Finding{.read = pending_.drawn + (read - mapping),
                     .copied = copied - read,
                     .weighed = Clock::now() - copied,
                     .frosted = finding_frosted(count),
                     .parts = count,
                     .waited = pending_.paints,
                     .black = found_.black,
                     .afresh = afresh,
                     .found = true,
                     .again = again};
}

std::size_t TextLayer::finding_frosted(std::size_t parts) const noexcept {
  return static_cast<std::size_t>(std::ranges::count_if(
      std::span(found_.parts).first(parts),
      [](const video::layout::PartFrost& part) { return part.blur > 0 || part.dim > 0.0F; }));
}

bool TextLayer::take_ground(ID2D1DeviceContext& canvas, float scale, std::span<const Part> parts, bool copy,
                            bool find, bool weigh) {
  ComPtr<ID2D1Image> image;
  canvas.GetTarget(&image);
  ComPtr<ID2D1Bitmap1> target;
  if (broken_ || image == nullptr || image.As(&target) < 0) {
    return false;
  }
  // The ground under the block (whole pixels), copied: the frost blurs and dims it.
  const Box reach = around(parts, kDrawReach);
  const D2D1_SIZE_U pixels = target->GetPixelSize();
  const auto at = [scale](float dips, std::uint32_t most, bool up) {
    const float scaled = up ? std::ceil(dips * scale) : std::floor(dips * scale);
    return static_cast<std::uint32_t>(std::clamp(scaled, 0.0F, static_cast<float>(most)));
  };
  const D2D1_RECT_U region{.left = at(reach.left, pixels.width, false),
                           .top = at(reach.top, pixels.height, false),
                           .right = at(reach.right, pixels.width, true),
                           .bottom = at(reach.bottom, pixels.height, true)};
  origin_ = D2D1::Point2U(region.left, region.top);
  reach_ = region;
  const bool sized = region.right > region.left && region.bottom > region.top;
  const Clock::time_point began = Clock::now();
  const bool ground = sized && (copy || (find && weigh)) && copy_ground(canvas, *target.Get(), region);
  const Clock::time_point copied = Clock::now();
  // (Recorded and found only in a whole paint: nothing is clipped then, and the target may change.)
  if (find && sized) {
    recorded_ = record(canvas, scale, parts);
    const Clock::time_point recorded = Clock::now();
    if (weigh && ground && recorded_) {
      find_frost(canvas, scale, parts);
    }
    steps_.copy = copied - began;
    steps_.record = recorded - copied;
    steps_.find = Clock::now() - recorded;
  }
  return ground;
}

void TextLayer::draw_frost(ID2D1DeviceContext& canvas, float scale, std::span<const Part> parts,
                           const TextColours& colours, D2D1_POINT_2F corner) {
  // Each part's frost, the least first: where feathered ones meet, the more needed lies on top.
  std::array<std::size_t, video::layout::kMostParts> order{};
  const std::span<std::size_t> drawn = std::span(order).first(parts.size());
  std::iota(drawn.begin(), drawn.end(), std::size_t{0});
  std::ranges::sort(drawn, [this](std::size_t one, std::size_t other) {
    const video::layout::PartFrost& first = found_.parts.at(one);
    const video::layout::PartFrost& second = found_.parts.at(other);
    return std::tie(first.dim, first.blur) < std::tie(second.dim, second.blur);
  });
  for (const std::size_t at : drawn) {
    const video::layout::PartFrost& need = found_.parts.at(at);
    if (need.blur == 0 && need.dim <= 0.0F) {
      continue;
    }
    PartEffects& part = parts_.at(at);
    const Image source = frost_source(canvas, need.blur, scale);
    const Image mask = frost_mask(canvas, at, parts[at].line == kBadgePart, scale);
    if (source == nullptr || mask == nullptr || !made(canvas, part.dim, CLSID_D2D1ColorMatrix) ||
        !made(canvas, part.frosted, CLSID_D2D1Composite)) {
      continue;
    }
    part.dim->SetInput(0, source.Get());
    (void)part.dim->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, dim_matrix(colours.tint, need.dim));
    part.frosted->SetInput(0, mask.Get());
    part.frosted->SetInputEffect(1, part.dim.Get());
    (void)part.frosted->SetValue(D2D1_COMPOSITE_PROP_MODE, D2D1_COMPOSITE_MODE_SOURCE_IN);
    canvas.DrawImage(part.frosted.Get(), corner);
  }
}

void TextLayer::draw_pills(ID2D1DeviceContext& canvas, std::span<const Part> parts,
                           const TextColours& colours, std::uint32_t accent, bool filled,
                           ID2D1SolidColorBrush& brush) {
  for (const Part& part : parts) {
    if (part.line != kBadgePart) {
      continue;
    }
    const D2D1_ROUNDED_RECT pill = rounded(part.card, kBadgeRadius);
    if (filled) {
      brush.SetColor(D2D1::ColorF(colours.badge_fill, video::layout::kBadgeFill));
      canvas.FillRoundedRectangle(pill, &brush);
    }
    brush.SetColor(D2D1::ColorF(accent));
    canvas.DrawRoundedRectangle(pill, &brush, kBadgeOutline);
  }
}

void TextLayer::draw_edges(ID2D1DeviceContext& canvas, float scale, std::span<const Part> parts,
                           const TextColours& colours, const Corner& corner, bool effects,
                           ID2D1SolidColorBrush& brush) {
  // The edge round each part's letters (without the effects: the letters moved, as a shadow).
  const LetterShape edge = video::layout::edge_shape(look_.edge);
  if (edge.opacity <= 0.0F) {
    return;
  }
  const float edge_opacity = edge.opacity * colours.edge_strength;
  const std::array<std::uint32_t, 4> look{colours.edge, std::bit_cast<std::uint32_t>(edge_opacity),
                                          std::bit_cast<std::uint32_t>(scale),
                                          static_cast<std::uint32_t>(look_.edge)};
  const std::uint64_t key = mixed(0, std::as_bytes(std::span(look)));
  for (std::size_t at = 0; at < parts.size(); ++at) {
    PartEffects& part = parts_.at(at);
    if (effects && (part.edge == nullptr || part.edge_of != part.letters.Get() || part.edge_key != key)) {
      part.edge = letter_shape(canvas, part.letters.Get(), edge, scale, colours.edge, edge_opacity,
                               part.edge_grow, part.edge_blur, part.edge_gain, &part.edge_colour);
      part.edge_of = part.letters.Get();
      part.edge_key = key;
      if (part.edge != nullptr) {
        (void)part.edge_colour->SetValue(D2D1_PROPERTY_CACHED, TRUE);
      }
    }
    const Image shaped = effects ? part.edge : nullptr;
    if (shaped != nullptr) {
      canvas.DrawImage(shaped.Get(), D2D1::Point2F(corner.pixels.x + (edge.dx * scale),
                                                   corner.pixels.y + (edge.dy * scale)));
    } else {
      constexpr float kShift = 2.0F;
      canvas.SetTransform(corner.kept);
      brush.SetColor(D2D1::ColorF(colours.edge, edge_opacity));
      canvas.DrawTextLayout(D2D1::Point2F(parts[at].origin.x + kShift, parts[at].origin.y + kShift),
                            parts[at].layout, &brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
      canvas.SetTransform(D2D1::Matrix3x2F::Identity());
    }
  }
}

void EdgedText::forget_target() noexcept {
  white_.Reset();
  made_ = {};
}

void EdgedText::paint(ID2D1DeviceContext& canvas, float scale, std::span<const Text> texts, TextEdge edge,
                      std::uint32_t colour, std::uint32_t edge_colour, ID2D1SolidColorBrush& brush) {
  texts = texts.first(std::min(texts.size(), kMostTexts));
  const LetterShape shape = video::layout::edge_shape(edge);
  D2D1_MATRIX_3X2_F kept{};
  canvas.GetTransform(&kept);
  if (shape.opacity > 0.0F &&
      (white_ != nullptr || canvas.CreateSolidColorBrush(D2D1::ColorF(kWhite), &white_) >= 0)) {
    canvas.SetTransform(D2D1::Matrix3x2F::Identity());
    for (std::size_t at = 0; at < texts.size(); ++at) {
      const Text& text = texts[at];
      Made& made = made_.at(at);
      // (The text, where and how large it is drawn, and its edge: any change, another key. Words, so
      // that no padding is hashed.)
      const std::array<std::uint32_t, 5> seen{
          std::bit_cast<std::uint32_t>(text.origin.x), std::bit_cast<std::uint32_t>(text.origin.y),
          std::bit_cast<std::uint32_t>(scale), edge_colour, static_cast<std::uint32_t>(edge)};
      const std::uint64_t key = mixed(text.key, std::as_bytes(std::span(seen)));
      if (made.edge == nullptr || made.key != key) {
        // (Recorded in the canvas's pixels: the edge drawn with no transform, as the band's are.)
        made.letters = recorded(canvas, D2D1::Matrix3x2F::Scale(scale, scale), [&] {
          canvas.DrawTextLayout(text.origin, text.layout, white_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        });
        made.edge =
            made.letters != nullptr
                ? TextLayer::letter_shape(canvas, made.letters.Get(), shape, scale, edge_colour,
                                          shape.opacity, made.grow, made.blur, made.gain, &made.colour)
                : nullptr;
        if (made.edge != nullptr) {
          // (Its output kept: drawn again unchanged, the effects are not run again.)
          (void)made.colour->SetValue(D2D1_PROPERTY_CACHED, TRUE);
        }
        made.key = key;
      }
      if (made.edge != nullptr) {
        canvas.DrawImage(made.edge.Get(), D2D1::Point2F(shape.dx * scale, shape.dy * scale));
      }
    }
    canvas.SetTransform(kept);
  }
  brush.SetColor(D2D1::ColorF(colour));
  for (const Text& text : texts) {
    canvas.DrawTextLayout(text.origin, text.layout, &brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
  }
}

void TextLayer::paint(ID2D1DeviceContext& canvas, float scale, std::span<const Part> parts,
                      std::uint32_t accent, bool find, ID2D1SolidColorBrush& brush) {
  parts = parts.first(std::min(parts.size(), video::layout::kMostParts));
  if (parts.empty()) {
    return;
  }
  const bool frost = frosted(look_.frost);
  const bool panel = look_.frost == Frost::Panel;
  // (Weighed: where a frost is found, or the color; the panel's text is white, its scrim its own.)
  const bool weigh = frost || (look_.colour == video::layout::TextColour::Auto && !panel);
  steps_ = {};
  if (find) {
    recorded_ = false;  // (a finding under way is let go: this paint starts the next)
    pending_.waiting = false;
  } else if (pending_.waiting && ++pending_.paints >= kPaintsToWait) {
    const Clock::time_point taking = Clock::now();
    take_frost();
    steps_.take = Clock::now() - taking;
  }
  const bool ground = take_ground(canvas, scale, parts, frost, find, weigh);
  if (find && !pending_.waiting) {
    known_ = false;  // (none could be asked for: the text as it is without one)
  }
  // While a finding is under way, the one before stands for the same text; new text waits for its
  // own (a few pictures) rather than flash in the other color.
  if (pending_.waiting && (!known_ || found_text_ != text_key(parts))) {
    return;
  }
  const bool black = known_ ? found_.black : look_.colour == video::layout::TextColour::Black && !panel;
  const TextColours& colours = black ? video::layout::kBlackText : video::layout::kWhiteText;
  const bool effects = recorded_ && !broken_;
  // (The frost and the edges in the copied ground's pixels; the pills and the letters as the canvas has
  // them.)
  Corner corner{.pixels = D2D1::Point2F(static_cast<float>(origin_.x), static_cast<float>(origin_.y))};
  canvas.GetTransform(&corner.kept);
  const bool frosting = frost && known_ && ground && effects;
  const Clock::time_point began = Clock::now();
  if (frosting) {
    canvas.SetTransform(D2D1::Matrix3x2F::Identity());
    draw_frost(canvas, scale, parts, colours, corner.pixels);
    canvas.SetTransform(corner.kept);
  }
  const Clock::time_point frosted = Clock::now();
  // The badges' fills where no frost is found, and their outlines; the edges; every part's letters.
  draw_pills(canvas, parts, colours, accent, !frosting, brush);
  canvas.SetTransform(D2D1::Matrix3x2F::Identity());
  draw_edges(canvas, scale, parts, colours, corner, effects, brush);
  canvas.SetTransform(corner.kept);
  const Clock::time_point edged = Clock::now();
  for (const Part& part : parts) {
    const std::uint32_t colour =
        part.line == kBadgePart
            ? colours.badge
            : colours.lines.at(std::min<std::size_t>(part.line, colours.lines.size() - 1));
    brush.SetColor(D2D1::ColorF(colour));
    canvas.DrawTextLayout(part.origin, part.layout, &brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
  }
  steps_.frost = frosted - began;
  steps_.edges = edged - frosted;
  steps_.letters = Clock::now() - edged;
  // With no frost drawn, nothing reached past the cards but their outlines and the letters' edge.
  if (!frosting || finding_frosted(parts.size()) == 0) {
    const Box close = around(parts, edge_reach(look_.edge) + kBadgeOutline);
    reach_ = D2D1_RECT_U{
        .left =
            std::max(reach_.left, static_cast<std::uint32_t>(std::max(0.0F, std::floor(close.left * scale)))),
        .top =
            std::max(reach_.top, static_cast<std::uint32_t>(std::max(0.0F, std::floor(close.top * scale)))),
        .right = std::min(reach_.right,
                          static_cast<std::uint32_t>(std::max(0.0F, std::ceil(close.right * scale)))),
        .bottom = std::min(reach_.bottom,
                           static_cast<std::uint32_t>(std::max(0.0F, std::ceil(close.bottom * scale))))};
  }
}

}  // namespace foc::layout
