#include "preview_presenter.h"

#include <Windows.h>

#include <d2d1helper.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <thread>
#include <vector>

#include "compose/cast_tap.h"
#include "core/thread_name.h"
#include "pacing/display_pacer.h"
#include "video_board.h"
#include "vis_host.h"

namespace foc {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

namespace {
// Not playing: this many pictures a second.
constexpr int kStillPicturesPerSecond = 2;
// The copy draws the picture for the next moment, finished this long before it. (Half a
// picture instead made no difference, 2026-12-05: the moments that find no new picture
// are the copy's own, under load.)
constexpr std::chrono::milliseconds kCopyReadyBefore{4};
// Still this long: the copy idles (no pictures asked of it).
constexpr std::chrono::seconds kCopyIdleAfter{3};
constexpr UINT kBytesPerPixel = 4;
constexpr UINT kBuffers = 2;
// IDCompositionDevice (dcomp.h names no IID constant for it).
constexpr GUID kCompositionDevice = {0xc37ea93a, 0xe7aa, 0x450d, {0xb1, 0x6f, 0x97, 0x46, 0xcb, 0x04, 0x07, 0xf3}};
}  // namespace

// DirectComposition over the preview's window: a visual on top of what the window draws,
// its content a swap chain the size of the copy's pictures; the compositor scales it to
// their place. On the presenter's thread only.
class PreviewPresenter::Graphics {
 public:
  explicit Graphics(HWND window) {
    if (D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                          D3D11_SDK_VERSION, device_.GetAddressOf(), nullptr, context_.GetAddressOf()) < 0) {
      return;
    }
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): untyped out pointers
    if (device_.As(&dxgi) < 0 || dxgi->GetAdapter(&adapter) < 0 ||
        adapter->GetParent(IID_IDXGIFactory2, reinterpret_cast<void**>(factory_.GetAddressOf())) < 0 ||
        DCompositionCreateDevice(dxgi.Get(), kCompositionDevice, reinterpret_cast<void**>(composition_.GetAddressOf())) <
            0 ||
        composition_->CreateTargetForHwnd(window, TRUE, target_.GetAddressOf()) < 0 ||
        composition_->CreateVisual(visual_.GetAddressOf()) < 0) {
      return;
    }
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    visual_->SetBitmapInterpolationMode(DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR);
    ready_ = target_->SetRoot(visual_.Get()) >= 0 && composition_->Commit() >= 0;
  }
  ~Graphics() {
    if (target_ != nullptr) {
      target_->SetRoot(nullptr);
      composition_->Commit();
    }
  }
  Graphics(const Graphics&) = delete;
  Graphics& operator=(const Graphics&) = delete;
  Graphics(Graphics&&) = delete;
  Graphics& operator=(Graphics&&) = delete;

  [[nodiscard]] bool ready() const noexcept { return ready_; }

  // A picture into the swap chain (made, or its buffers resized, for its size) and shown.
  [[nodiscard]] bool show(const HostedFrame& picture) {
    const auto width = static_cast<UINT>(picture.width);
    const auto height = static_cast<UINT>(picture.height);
    if (width == 0 || height == 0 || picture.pixels.size() < std::size_t{width} * height) {
      return true;  // nothing to show yet
    }
    if (chain_ == nullptr) {
      DXGI_SWAP_CHAIN_DESC1 description{};
      description.Width = width;
      description.Height = height;
      description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      description.SampleDesc.Count = 1;
      description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
      description.BufferCount = kBuffers;
      description.Scaling = DXGI_SCALING_STRETCH;
      description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
      description.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
      if (factory_->CreateSwapChainForComposition(device_.Get(), &description, nullptr, chain_.GetAddressOf()) < 0 ||
          visual_->SetContent(chain_.Get()) < 0) {
        chain_.Reset();
        return false;
      }
      width_ = width;
      height_ = height;
      place(area_);
    } else if (width != width_ || height != height_) {
      if (chain_->ResizeBuffers(kBuffers, width, height, DXGI_FORMAT_B8G8R8A8_UNORM, 0) < 0) {
        return false;
      }
      width_ = width;
      height_ = height;
      place(area_);
    }
    ComPtr<ID3D11Texture2D> buffer;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
    if (chain_->GetBuffer(0, IID_ID3D11Texture2D, reinterpret_cast<void**>(buffer.GetAddressOf())) < 0) {
      return false;
    }
    context_->UpdateSubresource(buffer.Get(), 0, nullptr, picture.pixels.data(), width * kBytesPerPixel, 0);
    return chain_->Present(0, 0) >= 0 && composition_->Commit() >= 0;
  }

  // The visual over `area` (the window's pixels), the picture scaled to fill it.
  void place(const RECT& area) {
    area_ = area;
    visual_->SetOffsetX(static_cast<float>(area.left));
    visual_->SetOffsetY(static_cast<float>(area.top));
    if (width_ != 0 && height_ != 0) {
      visual_->SetTransform(D2D1::Matrix3x2F::Scale(
          static_cast<float>(area.right - area.left) / static_cast<float>(width_),
          static_cast<float>(area.bottom - area.top) / static_cast<float>(height_)));
    }
  }

  void commit() { composition_->Commit(); }

 private:
  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext> context_;
  ComPtr<IDXGIFactory2> factory_;
  ComPtr<IDCompositionDevice> composition_;
  ComPtr<IDCompositionTarget> target_;
  ComPtr<IDCompositionVisual> visual_;
  ComPtr<IDXGISwapChain1> chain_;
  UINT width_ = 0;
  UINT height_ = 0;
  RECT area_{};
  bool ready_ = false;
};

PreviewPresenter::PreviewPresenter(HWND window, VisualiserHost& copy, visualisation_stream::ptr stream,
                                   int pictures_per_second, const GUID& visualizer)
    : window_(window),
      copy_(copy),
      visualizer_(visualizer),
      stream_(std::move(stream)),
      pictures_per_second_(std::max(pictures_per_second, 1)),
      ahead_(std::numeric_limits<double>::quiet_NaN()),
      quit_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
      tick_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
  if (quit_ == nullptr || tick_ == nullptr) {
    broken_.store(true);
    return;
  }
  pacer_ = std::make_unique<DisplayPacer>(tick_, kStillPicturesPerSecond);
  thread_ = std::thread([this] { run(); });
}

PreviewPresenter::~PreviewPresenter() {
  quitting_.store(true);
  if (quit_ != nullptr) {
    SetEvent(quit_);
  }
  if (thread_.joinable()) {
    thread_.join();
  }
  pacer_.reset();  // (it sets tick_)
  CastTap::instance().unwant();
  for (HANDLE handle : {tick_, quit_}) {
    if (handle != nullptr) {
      CloseHandle(handle);
    }
  }
}

void PreviewPresenter::place(const RECT& area) {
  const MutexLock lock(mutex_);
  if (EqualRect(&area, &area_) == FALSE) {
    area_ = area;
    moved_ = true;
  }
}

std::optional<double> PreviewPresenter::tapped_ahead() const noexcept {
  const double ahead = ahead_.load();
  return std::isnan(ahead) ? std::nullopt : std::optional<double>(ahead);
}

void PreviewPresenter::set_playing(bool moving, double position) noexcept {
  moving_.store(moving);
  position_.store(position);
}

void PreviewPresenter::run() {
  name_this_thread(L"foo_out_chromecast: preview");
  // Below the player's own threads, as the picture's are: the preview never takes a
  // processor from the user interface.
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  graphics_ = std::make_unique<Graphics>(window_);
  if (!graphics_->ready()) {
    graphics_.reset();
    broken_.store(true);
    return;
  }
  HostedFrame picture;
  std::uint64_t shown = 0;
  const std::array<HANDLE, 2> waits{quit_, tick_};
  constexpr DWORD kTick = WAIT_OBJECT_0 + 1;
  const auto period = std::chrono::nanoseconds(std::chrono::seconds(1)) / pictures_per_second_;
  Clock::time_point last_shown;
  while (!quitting_.load()) {
    const bool moving = moving_.load();
    pace(moving);
    if (WaitForMultipleObjects(static_cast<DWORD>(waits.size()), waits.data(), FALSE, INFINITE) != kTick ||
        quitting_.load()) {
      break;
    }
    bool place_now = false;
    const RECT area = take_area(place_now);
    choose_source(area);
    if (place_now) {
      graphics_->place(area);
    }
    if (take_picture(shown, picture)) {
      if (!graphics_->show(picture)) {
        broken_.store(true);
        break;
      }
      note_shown(moving, period, last_shown);
    } else {
      missed_ += moving ? 1 : 0;
      if (place_now) {
        graphics_->commit();
      }
    }
  }
  graphics_.reset();  // (on this thread, where it was made)
  if (shown_ > 0) {
    VideoBoard::instance().add_event(std::format(
        "Preview: {} pictures shown while playing; {} a picture's time or more late; longest gap {} ms; "
        "{} moments without a new picture from the copy",
        shown_, late_, std::chrono::duration_cast<std::chrono::milliseconds>(longest_).count(), missed_));
  }
}

// Before each wait: the pictures' rate, and whether the copy idles - showing the cast's own
// pictures, or still for a while (nothing asked of it).
void PreviewPresenter::pace(bool moving) {
  const Clock::time_point now = Clock::now();
  if (moving) {
    last_moved_ = now;
  }
  copy_.set_idle(tapping_ || (!moving && now - last_moved_ >= kCopyIdleAfter));
  pacer_->set_rate(moving ? pictures_per_second_ : kStillPicturesPerSecond);
}

// Where the pictures go now; `moved`: it changed since the last look.
RECT PreviewPresenter::take_area(bool& moved) {
  const MutexLock lock(mutex_);
  moved = moved_;
  moved_ = false;
  return area_;
}

// One instance: while a cast of this visualizer runs, its own pictures (CastTap), the copy
// idle and unfed meanwhile; otherwise the copy's, fed here.
void PreviewPresenter::choose_source(const RECT& area) {
  if (area.right > area.left && area.bottom > area.top) {
    CastTap::instance().want(CastTap::Wanted{.visualizer = visualizer_,
                                             .width = static_cast<std::uint32_t>(area.right - area.left),
                                             .height = static_cast<std::uint32_t>(area.bottom - area.top)});
  }
  if (const bool tapping = CastTap::instance().live(); tapping != tapping_) {
    tapping_ = tapping;
    VideoBoard::instance().add_event(tapping ? "Preview: the cast's own pictures (one instance; its copy idles)"
                                             : "Preview: its own copy's pictures again (the cast's stopped)");
  }
  if (!tapping_) {
    ahead_.store(std::numeric_limits<double>::quiet_NaN());
    // The copy draws the picture for the moment after this one, finished just before it.
    copy_.set_due(pacer_->following() - kCopyReadyBefore);
    feed();
  }
}

// The newest picture from where they come now, if there is a new one (`shown`: the copy's
// last shown).
bool PreviewPresenter::take_picture(std::uint64_t& shown, HostedFrame& picture) {
  if (!tapping_) {
    if (!copy_.latest(shown, picture)) {
      return false;
    }
    shown = picture.number;
    return true;
  }
  double ahead = 0.0;
  if (!CastTap::instance().latest(tap_shown_, picture, ahead)) {
    return false;
  }
  tap_shown_ = picture.number;
  ahead_.store(ahead);
  return true;
}

void PreviewPresenter::note_shown(bool moving, std::chrono::nanoseconds period, Clock::time_point& last) {
  const Clock::time_point now = Clock::now();
  if (moving && last != Clock::time_point{}) {
    const Clock::duration gap = now - last;
    ++shown_;
    late_ += gap >= period * 2 ? 1 : 0;
    longest_ = std::max(longest_, gap);
  }
  last = moving ? now : Clock::time_point{};
}

void PreviewPresenter::feed() {
  constexpr double kLongestGap = 0.5;  // more than this unfed: start afresh
  constexpr double kFirstStretch = 0.1;
  double now = 0.0;
  if (!stream_.is_valid() || !stream_->get_absolute_time(now)) {
    return;
  }
  if (fed_until_ < 0.0 || now < fed_until_ || now - fed_until_ > kLongestGap) {
    fed_until_ = now - kFirstStretch;
  }
  if (now <= fed_until_ || !stream_->get_chunk_absolute(chunk_, fed_until_, now - fed_until_) ||
      chunk_.get_sample_count() == 0) {
    return;
  }
  const std::size_t frames = chunk_.get_sample_count();
  const std::size_t channels = chunk_.get_channel_count();
  const std::span<const audio_sample> samples(chunk_.get_data(), frames * channels);
  samples_.resize(samples.size());
  std::ranges::transform(samples, samples_.begin(), [](audio_sample sample) { return static_cast<float>(sample); });
  copy_.feed(samples_, chunk_.get_srate(), static_cast<std::uint32_t>(channels), fed_until_);
  copy_.set_position(position_.load());
  fed_until_ += static_cast<double>(frames) / chunk_.get_srate();
}

}  // namespace foc
