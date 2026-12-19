#include "band_clock.h"

#include <dxgi.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace foc::layout {

using Microsoft::WRL::ComPtr;

bool BandClock::ready(ID2D1DeviceContext& canvas) {
  if (broken_) {
    return false;
  }
  // The card the canvas draws on (its target's).
  ComPtr<ID2D1Image> image;
  canvas.GetTarget(image.GetAddressOf());
  ComPtr<ID2D1Bitmap1> bitmap;
  ComPtr<IDXGISurface> surface;
  void* raw = nullptr;
  if (image == nullptr || image.As(&bitmap) < 0 || bitmap->GetSurface(surface.GetAddressOf()) < 0 ||
      surface->GetDevice(IID_ID3D11Device, &raw) < 0) {
    return false;
  }
  ComPtr<ID3D11Device> device;
  device.Attach(static_cast<ID3D11Device*>(raw));
  if (device == device_) {
    return true;
  }
  forget();
  device_ = device;
  device_->GetImmediateContext(context_.GetAddressOf());
  if (device_.As(&lock_) < 0) {
    broken_ = true;
    return false;
  }
  const D3D11_QUERY_DESC disjoint{.Query = D3D11_QUERY_TIMESTAMP_DISJOINT, .MiscFlags = 0};
  const D3D11_QUERY_DESC stamp{.Query = D3D11_QUERY_TIMESTAMP, .MiscFlags = 0};
  for (Frame& frame : ring_) {
    if (device_->CreateQuery(&disjoint, frame.disjoint.GetAddressOf()) < 0) {
      broken_ = true;
      return false;
    }
    for (ComPtr<ID3D11Query>& made : frame.stamps) {
      if (device_->CreateQuery(&stamp, made.GetAddressOf()) < 0) {
        broken_ = true;
        return false;
      }
    }
  }
  return true;
}

void BandClock::begin(ID2D1DeviceContext& canvas) {
  timing_ = nullptr;
  if (countdown_ > 0) {
    --countdown_;
    return;
  }
  Frame& frame = ring_.at(at_);
  if (!ready(canvas) || frame.pending) {
    return;  // (its turn again next band: the ring's oldest is not read yet)
  }
  countdown_ = kEvery - 1;
  (void)canvas.Flush();  // (what came before the band is not its)
  lock_->Enter();
  context_->Begin(frame.disjoint.Get());
  context_->End(frame.stamps.front().Get());
  lock_->Leave();
  timing_ = &frame;
  frame.relit = false;
  marked_ = 1;
}

void BandClock::tag_relit() noexcept {
  if (timing_ != nullptr) {
    timing_->relit = true;
  }
}

void BandClock::mark(Step step, ID2D1DeviceContext* canvas) {
  const std::size_t through = static_cast<std::size_t>(step) + 2;  // (the start's stamp, then the steps')
  if (timing_ == nullptr || marked_ >= through) {
    return;
  }
  // The steps not marked took nothing: their ends before Direct2D's queue goes to the card, this
  // step's after it.
  if (marked_ + 1 < through) {
    lock_->Enter();
    for (; marked_ + 1 < through; ++marked_) {
      context_->End(timing_->stamps.at(marked_).Get());
    }
    lock_->Leave();
  }
  if (canvas != nullptr) {
    (void)canvas->Flush();
  }
  lock_->Enter();
  context_->End(timing_->stamps.at(marked_).Get());
  ++marked_;
  lock_->Leave();
}

void BandClock::end() {
  if (timing_ == nullptr) {
    return;
  }
  mark(Step::Text, nullptr);
  lock_->Enter();
  context_->End(timing_->disjoint.Get());
  lock_->Leave();
  timing_->pending = true;
  timing_ = nullptr;
  at_ = (at_ + 1) % kRing;
}

std::optional<BandClock::Sample> BandClock::take() {
  if (device_ == nullptr) {
    return std::nullopt;
  }
  for (std::size_t step = 0; step < kRing; ++step) {
    Frame& frame = ring_.at((at_ + step) % kRing);  // (the oldest first)
    if (!frame.pending) {
      continue;
    }
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint{};
    std::array<std::uint64_t, kSteps + 1> ticks{};
    lock_->Enter();
    bool all = context_->GetData(frame.disjoint.Get(), &disjoint, sizeof(disjoint),
                                 D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
    for (std::size_t at = 0; all && at < ticks.size(); ++at) {
      all = context_->GetData(frame.stamps.at(at).Get(), &ticks.at(at), sizeof(std::uint64_t),
                              D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
    }
    lock_->Leave();
    if (!all) {
      return std::nullopt;  // (the later ones are not done either)
    }
    frame.pending = false;
    if (disjoint.Disjoint != FALSE || disjoint.Frequency == 0) {
      continue;  // (the card's clock changed pace meanwhile: not to be read)
    }
    constexpr double kMicrosPerSecond = 1.0e6;
    Sample sample;
    sample.relit = frame.relit;
    for (std::size_t at = 0; at < kSteps; ++at) {
      const std::uint64_t spent = ticks.at(at + 1) >= ticks.at(at) ? ticks.at(at + 1) - ticks.at(at) : 0;
      sample.micros.at(at) = static_cast<std::uint32_t>(
          std::min(static_cast<double>(spent) * kMicrosPerSecond / static_cast<double>(disjoint.Frequency),
                   static_cast<double>(UINT32_MAX)));
    }
    return sample;
  }
  return std::nullopt;
}

void BandClock::forget() noexcept {
  ring_ = {};
  timing_ = nullptr;
  marked_ = 0;
  at_ = 0;
  countdown_ = 0;
  lock_.Reset();
  context_.Reset();
  device_.Reset();
}

}  // namespace foc::layout
