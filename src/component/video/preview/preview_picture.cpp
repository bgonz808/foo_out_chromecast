#include "preview_picture.h"

#include <SDK/foobar2000.h>

#include <Windows.h>

#include <d2d1_1.h>
#include <d2d1helper.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "component/video/compose/cast_composer.h"
#include "component/video/compose/cast_tap.h"
#include "component/video/compose/layout_painter.h"
#include "component/video/layout/cover_worker.h"
#include "component/video/layout/layout_feed.h"
#include "component/video/layout/layout_scope.h"
#include "component/video/pacing/display_pacer.h"
#include "component/video/preview/place_overlay.h"
#include "component/video/video_board.h"
#include "component/video/vis_host.h"
#include "core/sync.h"
#include "core/thread_name.h"
#include "core/video/gpu/card_work.h"
#include "core/video/gpu/shared_pictures.h"
#include "core/video/layout/band_grid.h"
#include "core/video/route/inventory.h"

namespace foc::preview {

using Microsoft::WRL::ComPtr;
using Clock = PreviewPicture::Clock;

namespace {

// Nothing playing: this many pictures a second (enough to notice playback start).
constexpr int kStillPicturesPerSecond = 2;
// Playing, only the layout moving (a hosted window covers the visualizer's place): the bar and
// the times, this often.
constexpr int kLayoutPicturesPerSecond = 4;
// The copy draws the picture for the next moment, finished this long before it.
constexpr std::chrono::milliseconds kCopyReadyBefore{4};
// Still this long: the copy idles (no pictures asked of it).
constexpr std::chrono::seconds kCopyIdleAfter{3};
// After a new track, the full rate this long (its cover and band arrive within it).
constexpr std::chrono::seconds kNewTrackQuick{1};
// None new from the cast this long, and the note says so (its pictures come in bursts, under it).
constexpr std::chrono::seconds kNoneNewSaid{2};
// A new size (the window resized) is composed once it stayed this long; until then the picture
// of the size before is shown, scaled to fit.
constexpr std::chrono::milliseconds kSettle{200};
// After a picture could not be composed or shown (the device lost, ...): made again at most this
// often, and given up after this many tries in a row.
constexpr std::chrono::seconds kRetryEvery{1};
constexpr int kMostTries = 5;
// Covers out of the Timeline's band a while are let go: looked at this often.
constexpr std::chrono::seconds kLetGoEvery{1};
// A picture's least height: a smaller window shows it scaled down.
constexpr LONG kLeastHeight = 36;
// A reading of the position this far behind the one shown is a seek: the bar follows it. Less:
// the reading's own jitter, and the bar holds.
constexpr double kSeekBack = 0.5;
constexpr UINT kBuffers = 2;
constexpr UINT kFree = 0;  // shared_pictures.h's keys
constexpr UINT kFilled = 1;
constexpr DWORD kNoWait = 0;
// IDCompositionDevice (dcomp.h names no IID constant for it).
constexpr GUID kCompositionDevice = {
    0xc37ea93a, 0xe7aa, 0x450d, {0xb1, 0x6f, 0x97, 0x46, 0xcb, 0x04, 0x07, 0xf3}};

bool same(SIZE one, SIZE other) noexcept {
  return one.cx == other.cx && one.cy == other.cy;
}

}  // namespace

RECT fitted(SIZE client) noexcept {
  using video::layout::kCanvasHeight;
  using video::layout::kCanvasWidth;
  const auto width = static_cast<float>(std::max(client.cx, LONG{0}));
  const auto height = static_cast<float>(std::max(client.cy, LONG{0}));
  const float scale = std::min(width / kCanvasWidth, height / kCanvasHeight);
  const LONG left = std::lround((width - (kCanvasWidth * scale)) / 2.0F);
  const LONG top = std::lround((height - (kCanvasHeight * scale)) / 2.0F);
  return RECT{.left = left,
              .top = top,
              .right = left + std::lround(kCanvasWidth * scale),
              .bottom = top + std::lround(kCanvasHeight * scale)};
}

SIZE picture_size(int height, SIZE client) noexcept {
  using video::layout::kCanvasHeight;
  using video::layout::kCanvasWidth;
  if (height <= 0) {
    const RECT place = fitted(client);
    if (place.bottom - place.top >= kLeastHeight) {
      return SIZE{.cx = place.right - place.left, .cy = place.bottom - place.top};  // pixel for pixel
    }
    height = kLeastHeight;
  }
  return SIZE{.cx = std::lround((static_cast<float>(height) * kCanvasWidth) / kCanvasHeight), .cy = height};
}

// Everything the picture's thread makes and uses: made there, and let go there.
class PreviewPicture::Work {
 public:
  explicit Work(PreviewPicture& owner FOC_LIFETIMEBOUND)
      : owner_(owner),
        setup_(owner.setup_),
        choice_(owner.setup_.choice),
        tick_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
    for (std::size_t index = 0; index < layout::kScripts.size(); ++index) {
      titleformat_compiler::get()->compile_safe(scripts_.at(index), layout::kScripts.at(index));
    }
    stand_in_ = setup_.place == Place::StandIn;
    overlay_.set_spectrum(stand_in_);
    overlay_.set_problem(setup_.problem);
    if (tick_ != nullptr) {
      pacer_ = std::make_unique<DisplayPacer>(tick_, kStillPicturesPerSecond);
    }
  }
  ~Work() {
    pacer_.reset();  // (it sets tick_)
    let_go_graphics();
    if (tick_ != nullptr) {
      CloseHandle(tick_);
    }
  }
  Work(const Work&) = delete;
  Work& operator=(const Work&) = delete;
  Work(Work&&) = delete;
  Work& operator=(Work&&) = delete;

  void run();

 private:
  [[nodiscard]] bool make_graphics();
  void let_go_graphics() noexcept;
  void let_go_picture() noexcept;
  [[nodiscard]] bool build(SIZE size);
  [[nodiscard]] bool make_chain(SIZE size);
  void place();
  void picture(Clock::time_point started, bool moving);
  void learn(const metadb_handle_ptr& track);
  void times(Clock::time_point now, bool moving);
  void take_layout(Clock::time_point now);
  void relayout();
  [[nodiscard]] bool show_cast(bool moving);
  void want_cast();
  [[nodiscard]] bool show_whole(const video::SharedPicture& picture);
  void note_over(SIZE size, double ahead, std::chrono::seconds none_new);
  [[nodiscard]] std::chrono::seconds none_new() const;
  void let_go_whole() noexcept;
  void fill_place(bool moving);
  void choose_source();
  [[nodiscard]] bool take_picture();
  void feed_copy();
  void follow_wave(bool moving);
  void tell_track();
  void give_back_copies();
  void take_copies();
  [[nodiscard]] bool show(ID3D11Texture2D& picture);
  void lost(std::string_view what);
  void pace(bool moving);
  void note_shown(bool moving);
  [[nodiscard]] bool fail(std::wstring_view why);

  PreviewPicture& owner_;
  const PictureSetup& setup_;
  layout::LayoutChoice choice_;  // the layout drawn (setup_'s, until it changes in place: relayout)
  HANDLE tick_ = nullptr;        // a picture's moment (the pacer sets it)
  std::unique_ptr<DisplayPacer> pacer_;
  Given given_;

  // On the first card: the device, and the picture's visual on the window.
  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext> context_;
  ComPtr<IDXGIFactory2> factory_;
  ComPtr<IDCompositionDevice> composition_;
  ComPtr<IDCompositionTarget> target_;
  ComPtr<IDCompositionVisual> visual_;
  ComPtr<IDXGISwapChain1> chain_;
  // The cast's picture: its composer, the Timeline's text and band, the covers.
  std::unique_ptr<CastComposer> composer_;
  std::unique_ptr<layout::LayoutFeed> feed_;
  std::shared_ptr<layout::CoverDrop> covers_;
  std::unique_ptr<layout::CoverWorker> cover_worker_;
  PlaceOverlay overlay_;
  std::array<titleformat_object::ptr, layout::kScripts.size()> scripts_;
  layout::NowPlaying now_;
  metadb_handle_ptr learned_;  // the track the layout shows
  metadb_handle_ptr told_;     // the track the copy and the waveform were told
  HostedFrame frame_;          // the visualizer's latest picture (none yet: number 0)
  HostedFrame wave_frame_;     // the seek bar's waveform's (none: number 0)
  audio_chunk_impl chunk_;     // the copy's sound, kept between feeds
  std::vector<float> samples_;
  RECT placed_{};  // where the visual is, in the window's pixels
  SIZE composed_{};
  SIZE wanted_{};  // the size for the window as it is now
  SIZE placed_for_{};
  Clock::time_point wanted_since_;
  Clock::time_point failed_at_;
  Clock::time_point let_go_at_;
  Clock::time_point last_moved_;
  Clock::time_point learned_at_;  // when learned_ was learned
  Clock::time_point last_shown_;
  std::chrono::nanoseconds period_{};
  double shown_position_ = 0.0;
  double fed_until_ = -1.0;
  std::uint64_t cover_generation_ = 0;
  std::uint64_t pictures_ = 0;  // the visualizer's pictures taken (their numbers for the composer)
  std::uint64_t copy_shown_ = 0;
  std::uint64_t tap_shown_ = 0;
  // For the summary when it stops (the copy's pictures): pictures shown while moving, how many
  // came a picture's time or more late, the longest gap between two, the moments without one.
  std::uint64_t shown_ = 0;
  std::uint64_t late_ = 0;
  std::uint64_t missed_ = 0;
  Clock::duration longest_{};
  int tries_ = 0;                  // failures in a row
  bool learned_once_ = false;      // the layout was told a track since it was made
  bool present_ = false;           // the picture is shown even if nothing was drawn (a new chain)
  bool rebuild_ = false;           // the composer is made again at the next picture
  bool stand_in_ = false;          // the built-in spectrum stands in
  bool tapping_ = false;           // the cast's own pictures are shown in the visualizer's place
  Clock::time_point cast_new_at_;  // the cast's last new picture (or since its were shown)
  double cast_ahead_ = -1.0;       // and how far ahead of the TV it was
  // The cast's own pictures, whole (show_cast): shown as they come, nothing composed here.
  bool whole_ = false;
  std::shared_ptr<const video::SharedRing> whole_ring_;  // the ring the locks below are of
  std::array<ComPtr<IDXGIKeyedMutex>, video::kSharedSlots> whole_locks_;
  std::uint64_t whole_shown_ = 0;
  // How far ahead of the TV they are, said in a layer of its own over them: drawn when it changes.
  ComPtr<ID2D1DeviceContext> note_context_;
  ComPtr<IDCompositionVisual> note_visual_;
  ComPtr<IDCompositionSurface> note_surface_;
  SIZE note_for_{};  // the picture's size it was drawn for (none: not drawn)
};

void PreviewPicture::Work::run() {
  if (pacer_ == nullptr) {
    (void)fail(L"The preview's timer could not be made.");
    return;
  }
  const std::array<HANDLE, 3> waits{owner_.quit_, tick_, owner_.nudge_};
  constexpr DWORD kQuit = WAIT_OBJECT_0;
  period_ = std::chrono::nanoseconds(std::chrono::seconds(1)) / std::max(setup_.pictures_per_second, 1);
  const Clock::time_point started = Clock::now();
  bool moving = false;
  while (!owner_.quitting_.load()) {
    pace(moving);
    if (WaitForMultipleObjects(static_cast<DWORD>(waits.size()), waits.data(), FALSE, INFINITE) == kQuit ||
        owner_.quitting_.load()) {
      break;
    }
    owner_.take(given_);
    moving = given_.playing.playing && !given_.playing.paused;
    if (device_ == nullptr) {
      if (Clock::now() - failed_at_ < kRetryEvery) {
        continue;
      }
      if (!make_graphics()) {
        break;
      }
    }
    picture(started, moving);
    if (owner_.broken_.load()) {
      break;
    }
  }
  if (shown_ > 0) {
    VideoBoard::instance().add_event(std::format(
        "Preview: {} pictures shown while playing; {} a picture's time or more late; longest gap {} ms; "
        "{} moments without a new picture from the copy",
        shown_, late_, std::chrono::duration_cast<std::chrono::milliseconds>(longest_).count(), missed_));
  }
}

bool PreviewPicture::Work::fail(std::wstring_view why) {
  owner_.fail(std::wstring(why));
  return false;
}

// The device on the first card (as the cast's own, when its encoder is not a card's), and a
// visual on the window - behind its children (a hosted visualizer's window) - for the picture.
bool PreviewPicture::Work::make_graphics() {
  const std::optional<std::uint64_t> card = video::route::first_card();
  if (!card) {
    return fail(L"No graphics card was found for the preview.");
  }
  device_ = video::make_work_device(*card);
  if (device_ == nullptr) {
    return fail(L"The preview could not be started on the graphics card.");
  }
  device_->GetImmediateContext(context_.GetAddressOf());
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> adapter;
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): untyped out pointers
  if (device_.As(&dxgi) < 0 || dxgi->GetAdapter(&adapter) < 0 ||
      adapter->GetParent(IID_IDXGIFactory2, reinterpret_cast<void**>(factory_.GetAddressOf())) < 0 ||
      DCompositionCreateDevice(dxgi.Get(), kCompositionDevice,
                               reinterpret_cast<void**>(composition_.GetAddressOf())) < 0 ||
      composition_->CreateTargetForHwnd(setup_.window, FALSE, target_.GetAddressOf()) < 0 ||
      composition_->CreateVisual(visual_.GetAddressOf()) < 0) {
    let_go_graphics();
    return fail(L"The preview's picture could not be shown in its window (DirectComposition).");
  }
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  visual_->SetBitmapInterpolationMode(DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR);
  if (target_->SetRoot(visual_.Get()) < 0 || composition_->Commit() < 0) {
    let_go_graphics();
    return fail(L"The preview's picture could not be shown in its window (DirectComposition).");
  }
  return true;
}

void PreviewPicture::Work::let_go_picture() noexcept {
  let_go_whole();
  overlay_.forget_target();
  feed_.reset();  // (its band worker's thread ends)
  composer_.reset();
  cover_worker_.reset();  // (its thread ends)
  covers_.reset();
  composed_ = SIZE{};
  learned_once_ = false;
}

void PreviewPicture::Work::let_go_graphics() noexcept {
  let_go_picture();
  if (target_ != nullptr) {
    (void)target_->SetRoot(nullptr);
    (void)composition_->Commit();
  }
  chain_.Reset();
  visual_.Reset();
  target_.Reset();
  composition_.Reset();
  factory_.Reset();
  if (context_ != nullptr) {
    context_->ClearState();
    context_->Flush();
  }
  context_.Reset();
  device_.Reset();
  placed_ = RECT{};
  placed_for_ = SIZE{};
}

// What showing the cast's whole pictures holds: let go (the ring's textures stay the cast's).
void PreviewPicture::Work::let_go_whole() noexcept {
  whole_locks_ = {};
  whole_ring_.reset();
  if (note_visual_ != nullptr && visual_ != nullptr) {
    (void)visual_->RemoveVisual(note_visual_.Get());
    (void)composition_->Commit();
  }
  note_visual_.Reset();
  note_surface_.Reset();
  note_context_.Reset();
  note_for_ = SIZE{};
}

// The swap chain the visual shows, `size` pixels: made, or its buffers made again at that size.
bool PreviewPicture::Work::make_chain(SIZE size) {
  const auto width = static_cast<UINT>(size.cx);
  const auto height = static_cast<UINT>(size.cy);
  if (chain_ != nullptr) {
    return chain_->ResizeBuffers(kBuffers, width, height, DXGI_FORMAT_B8G8R8A8_UNORM, 0) >= 0;
  }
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
  if (factory_->CreateSwapChainForComposition(device_.Get(), &description, nullptr, chain_.GetAddressOf()) <
          0 ||
      visual_->SetContent(chain_.Get()) < 0) {
    chain_.Reset();
    return false;
  }
  return true;
}

// The cast's composer for pictures of `size`, laid out as chosen: as the cast makes one per
// stream - with the Timeline's feed and a cover worker - and the chain at that size.
bool PreviewPicture::Work::build(SIZE size) {
  let_go_picture();
  const auto width = static_cast<std::uint32_t>(size.cx);
  const auto height = static_cast<std::uint32_t>(size.cy);
  const layout::LayoutChoice& choice = choice_;
  composer_ = std::make_unique<CastComposer>(*device_.Get(), width, height, choice);
  if (!composer_->ready()) {
    const std::string why = composer_->problem();
    composer_.reset();
    return fail(layout::wide(why));
  }
  composer_->set_overlay(&overlay_);
  if (choice.layout_c()) {
    feed_ = std::make_unique<layout::LayoutFeed>(choice,
                                                 static_cast<float>(height) / video::layout::kCanvasHeight);
  }
  covers_ = std::make_shared<layout::CoverDrop>();
  {
    const MutexLock lock(covers_->mutex);
    covers_->ground = choice.layout_c();
    covers_->side = video::layout::cover_pixels(choice.shape(),
                                                static_cast<float>(height) / video::layout::kCanvasHeight);
  }
  cover_worker_ = std::make_unique<layout::CoverWorker>(covers_);
  if (!make_chain(size)) {
    let_go_picture();
    return fail(L"The preview's picture could not be shown in its window (its swap chain).");
  }
  composed_ = size;
  present_ = true;
  rebuild_ = false;
  placed_for_ = SIZE{};  // placed again for its size
  return true;
}

// The layout changed (PreviewPicture::relayout): taken by the composer in place, as the cast's is
// (video_pipeline.cpp take_recompose) - its covers, text and band kept, the copy resized where its place
// changed; else the picture made again for it.
void PreviewPicture::Work::relayout() {
  std::optional<layout::LayoutChoice> to = owner_.take_relayout();
  if (!to || *to == choice_) {
    return;
  }
  const layout::LayoutChoice was = choice_;
  choice_ = *to;
  if (composer_ == nullptr || rebuild_) {
    return;  // (made for it as it is next made)
  }
  const Clock::time_point began = Clock::now();
  if (!composer_->retune(was, choice_)) {
    rebuild_ = true;
    return;
  }
  const float scale = static_cast<float>(composed_.cy) / video::layout::kCanvasHeight;
  if (feed_ != nullptr) {
    feed_->retune(choice_, scale, *composer_);
  }
  if (covers_ != nullptr && cover_worker_ != nullptr) {
    const UINT side = video::layout::cover_pixels(choice_.shape(), scale);
    const layout::LayoutParts parts = layout::layout_parts(was, choice_);
    bool again = false;
    {
      const MutexLock lock(covers_->mutex);
      again = covers_->side != side || (parts & (layout::part::kShape | layout::part::kCurrent)) != 0;
      covers_->again = covers_->again || again;
      covers_->side = side;
      cover_generation_ = again ? ++covers_->generation : cover_generation_;
    }
    if (again) {
      cover_worker_->ask(learned_, cover_generation_);
    }
  }
  // The copy draws for its place's new size (its own while the cast's pictures are not shown whole).
  if (setup_.place == Place::Copy && setup_.copy != nullptr && !stand_in_ && !whole_) {
    const auto width = static_cast<std::uint32_t>(composed_.cx);
    const auto height = static_cast<std::uint32_t>(composed_.cy);
    const SIZE before = CastComposer::visualiser_size(width, height, was.shape());
    const SIZE after = CastComposer::visualiser_size(width, height, choice_.shape());
    if (after.cx != before.cx || after.cy != before.cy) {
      setup_.copy->resize(after.cx, after.cy);
    }
  }
  present_ = true;
  VideoBoard::instance().add_event(
      std::format("Preview: the layout changed in place in {:.1f} ms - its covers and visualizer kept",
                  std::chrono::duration<double, std::milli>(Clock::now() - began).count()));
}

// The visual over the picture's place in the window, the picture scaled to fill it (at the size
// the window fits: pixel for pixel).
void PreviewPicture::Work::place() {
  const RECT area = fitted(given_.client);
  if (chain_ == nullptr || composed_.cx <= 0 ||
      (EqualRect(&area, &placed_) != FALSE && same(placed_for_, composed_))) {
    return;
  }
  placed_ = area;
  placed_for_ = composed_;
  visual_->SetOffsetX(static_cast<float>(area.left));
  visual_->SetOffsetY(static_cast<float>(area.top));
  visual_->SetTransform(
      D2D1::Matrix3x2F::Scale(static_cast<float>(area.right - area.left) / static_cast<float>(composed_.cx),
                              static_cast<float>(area.bottom - area.top) / static_cast<float>(composed_.cy)));
  (void)composition_->Commit();
}

void PreviewPicture::Work::picture(Clock::time_point started, bool moving) {
  const Clock::time_point now = Clock::now();
  if (given_.client.cx <= 0 || given_.client.cy <= 0) {
    return;  // (not laid out yet)
  }
  const SIZE size = picture_size(setup_.height, given_.client);
  if (!same(size, wanted_)) {
    wanted_ = size;
    wanted_since_ = now;
  }
  if (show_cast(moving)) {
    return;
  }
  tell_track();
  relayout();
  const bool make =
      composer_ == nullptr || rebuild_ || (!same(wanted_, composed_) && now - wanted_since_ >= kSettle);
  if (make && (now - failed_at_ < kRetryEvery || !build(wanted_))) {
    return;
  }
  place();
  if (!learned_once_ || given_.playing.track != learned_) {
    learn(given_.playing.track);
  }
  times(now, moving);
  now_.clock = std::chrono::duration<double>(now - started).count();
  take_layout(now);
  fill_place(moving);
  if (rebuild_) {
    return;
  }
  follow_wave(moving);
  ID3D11Texture2D* made = composer_->compose(now_, frame_, wave_frame_.number != 0 ? &wave_frame_ : nullptr);
  if (made == nullptr) {
    lost("the picture could not be composed");
    return;
  }
  if ((composer_->drew() || present_) && !show(*made)) {
    lost("the picture could not be shown");
    return;
  }
  tries_ = 0;
}

// A track begins (none: nothing playing): its text, the Timeline's band, its cover asked for - as
// the cast's picture thread learns a track.
void PreviewPicture::Work::learn(const metadb_handle_ptr& track) {
  learned_ = track;
  learned_at_ = Clock::now();
  learned_once_ = true;
  now_.playing = track.is_valid();
  for (std::size_t index = 0; index < layout::kScripts.size(); ++index) {
    pfc::string8 text;
    if (track.is_valid() && scripts_.at(index).is_valid()) {
      track->format_title(nullptr, text, scripts_.at(index), nullptr);
    }
    now_.lines.at(index) = layout::wide(std::string_view(text.c_str(), text.length()));
  }
  now_.second = -1;  // the times are written again
  now_.total_second = -1;
  shown_position_ = 0.0;
  if (feed_ != nullptr) {
    feed_->learn(track, *composer_);
  }
  {
    const MutexLock lock(covers_->mutex);
    cover_generation_ = ++covers_->generation;
  }
  cover_worker_->ask(track, cover_generation_);
}

// The elapsed time: as read on the UI thread a few times a second, run on since while playing.
void PreviewPicture::Work::times(Clock::time_point now, bool moving) {
  const double length = given_.playing.length;
  double position = given_.playing.position;
  if (moving) {
    position += std::chrono::duration<double>(now - given_.read_at).count();
  }
  if (length > 0.0) {
    position = std::min(position, length);
  }
  if (position < shown_position_ && shown_position_ - position < kSeekBack) {
    position = shown_position_;
  }
  shown_position_ = position;
  now_.paused = given_.playing.paused;
  (void)layout::set_times(now_, given_.playing.playing ? position : 0.0,
                          given_.playing.playing ? length : 0.0);
}

// What the layout's workers made since: the cover, the Timeline's band.
void PreviewPicture::Work::take_layout(Clock::time_point now) {
  layout::CoverPixels cover;
  bool fresh = false;
  {
    const MutexLock lock(covers_->mutex);
    if (std::exchange(covers_->ready, false) && !std::exchange(covers_->same, false)) {
      cover = std::move(covers_->cover);
      covers_->cover = layout::CoverPixels{};
      fresh = true;
    }
  }
  if (fresh) {
    composer_->set_cover(cover);
  }
  if (feed_ != nullptr) {
    (void)feed_->take(*composer_);
  }
  if (now - let_go_at_ >= kLetGoEvery) {
    let_go_at_ = now;
    composer_->let_go_unused(now);
  }
}

// The visualizer's place: the copy's latest picture (or the cast's own), or the stand-in.
void PreviewPicture::Work::fill_place(bool moving) {
  if (setup_.place == Place::Copy && !stand_in_ && setup_.copy != nullptr) {
    if (setup_.copy->state() == VisualiserHost::State::Failed) {
      // The copy could not be started (or stopped working): the spectrum stands in, said why.
      stand_in_ = true;
      overlay_.set_spectrum(true);
      overlay_.set_problem(layout::wide(setup_.copy->problem()) + L" Showing the built-in spectrum.");
      overlay_.set_ahead(std::nullopt);
      frame_ = HostedFrame{};
      rebuild_ = true;  // (made again at once: the copy's last picture goes)
      return;
    }
    choose_source();
    if (take_picture()) {
      note_shown(moving);
    } else {
      missed_ += moving ? 1 : 0;
    }
  }
  if (stand_in_) {
    overlay_.update(setup_.stream);
  }
}

// The preview drawing as the cast will, while a cast of its visualizer runs on this card: the cast's
// own pictures, whole (CastTap), shown as they come. Nothing is composed here meanwhile - the
// composer is let go, and made again when they stop - and the copy and the waveform idle. False:
// composed here (the cast's pictures, if any, only in the visualizer's place: choose_source).
bool PreviewPicture::Work::show_cast(bool moving) {
  if (setup_.place != Place::Copy || setup_.copy == nullptr || stand_in_) {
    return false;
  }
  want_cast();
  if (const bool whole = CastTap::instance().live() == CastTap::Live::Whole; whole != whole_) {
    whole_ = whole;
    VideoBoard::instance().add_event(
        whole ? "Preview: the cast's own pictures, whole (nothing composed here; its copies given back)"
              : "Preview: composed here again (the cast's pictures stopped)");
    let_go_picture();  // (composed again from the start when they stop)
    tapping_ = false;
    cast_new_at_ = Clock::now();
    if (whole) {
      give_back_copies();
    } else {
      take_copies();
    }
  }
  if (!whole_) {
    return false;
  }
  video::SharedPicture picture;
  double ahead = 0.0;
  const std::uint64_t number = CastTap::instance().latest_whole(whole_shown_, picture, ahead);
  if (number == 0) {
    missed_ += moving ? 1 : 0;
    if (chain_ != nullptr) {
      note_over(composed_, cast_ahead_, none_new());  // (how long none came, once that is long)
    }
    return true;
  }
  if (!show_whole(picture)) {
    lost("the cast's picture could not be shown");
    return true;
  }
  whole_shown_ = number;
  cast_new_at_ = Clock::now();
  cast_ahead_ = ahead;
  if (chain_ != nullptr) {
    note_over(composed_, ahead, std::chrono::seconds{0});
  }
  note_shown(moving);
  tries_ = 0;
  return true;
}

// How long none new came from the cast, in whole seconds, once that is long enough to say (else 0).
std::chrono::seconds PreviewPicture::Work::none_new() const {
  const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - cast_new_at_);
  return seconds >= kNoneNewSaid ? seconds : std::chrono::seconds{0};
}

// The copy and the waveform are not needed while the cast's own pictures are shown whole: given back
// (Copies keeps a given-back copy for the next host).
void PreviewPicture::Work::give_back_copies() {
  setup_.copy->stop();
  if (setup_.wave != nullptr) {
    setup_.wave->stop();
  }
  told_.release();
  copy_shown_ = 0;  // (a new session counts its pictures from the start)
  wave_frame_.number = 0;
  fed_until_ = -1.0;
}

// And taken again when the cast's pictures stop: at the sizes they were started at.
void PreviewPicture::Work::take_copies() {
  const SIZE place = CastComposer::visualiser_size(static_cast<std::uint32_t>(wanted_.cx),
                                                   static_cast<std::uint32_t>(wanted_.cy), choice_.shape());
  setup_.copy->start(setup_.visualizer, place.cx, place.cy);
  if (setup_.wave != nullptr && setup_.wave_size.cx > 0 && setup_.wave_size.cy > 0) {
    setup_.wave->start(setup_.wave_element, setup_.wave_size.cx, setup_.wave_size.cy,
                       setup_.pictures_per_second);
  }
  tell_track();
}

// The track playing, to the copy and the waveform when it changes.
void PreviewPicture::Work::tell_track() {
  if (given_.playing.track == told_) {
    return;
  }
  told_ = given_.playing.track;
  if (setup_.copy != nullptr) {
    setup_.copy->set_track(told_);
  }
  if (setup_.wave != nullptr) {
    setup_.wave->set_track(told_);
  }
}

// What the preview wants of a cast of its visualizer: its place's size and the whole picture's (the
// window's), and the device a whole one is handed over on.
void PreviewPicture::Work::want_cast() {
  const SIZE place = CastComposer::visualiser_size(static_cast<std::uint32_t>(wanted_.cx),
                                                   static_cast<std::uint32_t>(wanted_.cy), choice_.shape());
  if (place.cx <= 0 || place.cy <= 0) {
    return;
  }
  CastTap::instance().want(CastTap::Wanted{.visualizer = setup_.visualizer,
                                           .width = static_cast<std::uint32_t>(place.cx),
                                           .height = static_cast<std::uint32_t>(place.cy),
                                           .picture_width = static_cast<std::uint32_t>(wanted_.cx),
                                           .picture_height = static_cast<std::uint32_t>(wanted_.cy),
                                           .reader = device_});
}

// One of the cast's whole pictures into the swap chain (at its size: the compositor scales it into
// place), how far ahead of the TV it is said over it, and shown. Only from textures made on this
// device (opened here once written to, they would never be freed: shared_pictures.h).
bool PreviewPicture::Work::show_whole(const video::SharedPicture& picture) {
  if (picture.ring == nullptr || picture.ring->maker.Get() != device_.Get()) {
    return true;  // (made for a device before this one: the next comes on this)
  }
  const SIZE size{.cx = static_cast<LONG>(picture.ring->width),
                  .cy = static_cast<LONG>(picture.ring->height)};
  if (chain_ == nullptr || !same(size, composed_)) {
    if (!make_chain(size)) {
      return false;
    }
    composed_ = size;
    placed_for_ = SIZE{};
  }
  place();
  if (picture.ring != whole_ring_) {
    whole_ring_ = picture.ring;
    for (std::size_t slot = 0; slot < video::kSharedSlots; ++slot) {
      whole_locks_.at(slot).Reset();
      (void)picture.ring->textures.at(slot).As(&whole_locks_.at(slot));
    }
  }
  IDXGIKeyedMutex* lock = whole_locks_.at(picture.slot).Get();
  // Replaced by a newer one just then (or not to be had): the picture before stays.
  if (lock == nullptr || lock->AcquireSync(kFilled, kNoWait) != S_OK) {
    return true;
  }
  ComPtr<ID3D11Texture2D> buffer;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  void** const into = reinterpret_cast<void**>(buffer.GetAddressOf());
  const bool got = chain_->GetBuffer(0, IID_ID3D11Texture2D, into) >= 0;
  if (got) {
    context_->CopyResource(buffer.Get(), picture.ring->textures.at(picture.slot).Get());
  }
  (void)lock->ReleaseSync(kFree);
  return got && chain_->Present(0, 0) >= 0;
}

// How far ahead of the TV the cast's pictures are, said over the visualizer's place as the composer
// has the overlay say it - in a composition layer of its own over the picture, drawn again only when
// the whole seconds change (not over each picture: nothing is drawn per picture here but the copy).
void PreviewPicture::Work::note_over(SIZE size, double ahead, std::chrono::seconds none_new) {
  overlay_.set_ahead(ahead, none_new);  // (changed only if what it says does)
  if (note_visual_ != nullptr && !overlay_.changed() && same(size, note_for_)) {
    return;
  }
  // (In the canvas's units, scaled to the picture.)
  const video::layout::Box place = video::layout::visualiser_area(choice_.shape());
  const D2D1_RECT_F area = D2D1::RectF(place.left, place.top, place.right, place.bottom);
  const D2D1_RECT_F band = PlaceOverlay::note_band(area);
  const float scale = static_cast<float>(size.cy) / video::layout::kCanvasHeight;
  const auto width = static_cast<UINT>(std::ceil((band.right - band.left) * scale));
  const auto height = static_cast<UINT>(std::ceil((band.bottom - band.top) * scale));
  if (width == 0 || height == 0) {
    return;
  }
  if (note_context_ == nullptr) {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<ID2D1Device> drawing;
    if (device_.As(&dxgi) < 0 || D2D1CreateDevice(dxgi.Get(), nullptr, &drawing) < 0 ||
        drawing->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &note_context_) < 0) {
      note_context_.Reset();
      return;
    }
    overlay_.forget_target();  // (its brush was the composer's)
  }
  if (note_visual_ == nullptr) {
    if (composition_->CreateVisual(&note_visual_) < 0 ||
        visual_->AddVisual(note_visual_.Get(), TRUE, nullptr) < 0) {
      note_visual_.Reset();
      return;
    }
  }
  if (!same(size, note_for_)) {
    note_surface_.Reset();
    if (composition_->CreateSurface(width, height, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_PREMULTIPLIED,
                                    &note_surface_) < 0 ||
        note_visual_->SetContent(note_surface_.Get()) < 0) {
      note_surface_.Reset();
      return;
    }
    (void)note_visual_->SetOffsetX(band.left * scale);
    (void)note_visual_->SetOffsetY(band.top * scale);
  }
  ComPtr<IDXGISurface> surface;
  POINT offset{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  if (note_surface_->BeginDraw(nullptr, IID_IDXGISurface, reinterpret_cast<void**>(surface.GetAddressOf()),
                               &offset) < 0) {
    return;
  }
  // (Drawn into, never drawn from: the analyzer's enum check takes the pair for a value out of range.)
  constexpr std::uint32_t kTarget = static_cast<std::uint32_t>(D2D1_BITMAP_OPTIONS_TARGET) |
                                    static_cast<std::uint32_t>(D2D1_BITMAP_OPTIONS_CANNOT_DRAW);
  const D2D1_BITMAP_PROPERTIES1 properties{
      .pixelFormat = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
      .dpiX = USER_DEFAULT_SCREEN_DPI,
      .dpiY = USER_DEFAULT_SCREEN_DPI,
      .bitmapOptions = std::bit_cast<D2D1_BITMAP_OPTIONS>(kTarget),
      .colorContext = nullptr};
  ComPtr<ID2D1Bitmap1> target;
  if (note_context_->CreateBitmapFromDxgiSurface(surface.Get(), &properties, &target) >= 0) {
    note_context_->SetTarget(target.Get());
    note_context_->BeginDraw();
    // (The surface may be part of a larger one: only its own pixels are cleared and drawn.)
    const auto left = static_cast<float>(offset.x);
    const auto top = static_cast<float>(offset.y);
    note_context_->SetTransform(D2D1::Matrix3x2F::Identity());
    note_context_->PushAxisAlignedClip(
        D2D1::RectF(left, top, left + static_cast<float>(width), top + static_cast<float>(height)),
        D2D1_ANTIALIAS_MODE_ALIASED);
    note_context_->Clear(D2D1::ColorF(0, 0.0F));
    note_context_->SetTransform(D2D1::Matrix3x2F::Translation(-band.left, -band.top) *
                                D2D1::Matrix3x2F::Scale(scale, scale) *
                                D2D1::Matrix3x2F::Translation(left, top));
    overlay_.paint(*note_context_.Get(), area, true);
    note_context_->PopAxisAlignedClip();
    (void)note_context_->EndDraw();
    note_context_->SetTarget(nullptr);
  }
  (void)note_surface_->EndDraw();
  (void)composition_->Commit();
  note_for_ = size;
}

// One instance: while a cast of this visualizer runs, its own pictures (CastTap), the copy idle and
// unfed meanwhile; otherwise the copy's, fed here.
void PreviewPicture::Work::choose_source() {
  if (const bool tapping = CastTap::instance().live() == CastTap::Live::Place; tapping != tapping_) {
    tapping_ = tapping;
    VideoBoard::instance().add_event(tapping
                                         ? "Preview: the cast's own pictures (one instance; its copy idles)"
                                         : "Preview: its own copy's pictures again (the cast's stopped)");
    cast_new_at_ = Clock::now();
  }
  if (tapping_) {
    overlay_.set_ahead(cast_ahead_, none_new());  // (a new one says how far ahead instead: take_picture)
  } else {
    overlay_.set_ahead(std::nullopt);
    // The copy draws the picture for the moment after this one, finished just before it.
    setup_.copy->set_due(pacer_->following() - kCopyReadyBefore);
    feed_copy();
  }
}

// The newest picture from where they come now, if there is a new one.
bool PreviewPicture::Work::take_picture() {
  if (!tapping_) {
    if (!setup_.copy->latest(copy_shown_, frame_)) {
      return false;
    }
    copy_shown_ = frame_.number;
  } else {
    double ahead = 0.0;
    if (!CastTap::instance().latest(tap_shown_, frame_, ahead)) {
      return false;
    }
    tap_shown_ = frame_.number;
    cast_new_at_ = Clock::now();
    cast_ahead_ = ahead;
    overlay_.set_ahead(ahead);
  }
  frame_.number = ++pictures_;  // (the two count apart: the composer sees one count)
  return true;
}

void PreviewPicture::Work::feed_copy() {
  constexpr double kLongestGap = 0.5;  // more than this unfed: start afresh
  constexpr double kFirstStretch = 0.1;
  double now = 0.0;
  if (!setup_.stream.is_valid() || !setup_.stream->get_absolute_time(now)) {
    return;
  }
  if (fed_until_ < 0.0 || now < fed_until_ || now - fed_until_ > kLongestGap) {
    fed_until_ = now - kFirstStretch;
  }
  if (now <= fed_until_ || !setup_.stream->get_chunk_absolute(chunk_, fed_until_, now - fed_until_) ||
      chunk_.get_sample_count() == 0) {
    return;
  }
  const std::size_t frames = chunk_.get_sample_count();
  const std::size_t channels = chunk_.get_channel_count();
  const std::span<const audio_sample> samples(chunk_.get_data(), frames * channels);
  samples_.resize(samples.size());
  std::ranges::transform(samples, samples_.begin(),
                         [](audio_sample sample) { return static_cast<float>(sample); });
  setup_.copy->feed(samples_, chunk_.get_srate(), static_cast<std::uint32_t>(channels), fed_until_);
  setup_.copy->set_position(given_.playing.position);
  fed_until_ += static_cast<double>(frames) / chunk_.get_srate();
}

// The seek bar's waveform, hosted as the cast's is: told where the track is, idle as the copy is, and its
// newest picture taken. Failed: the bar is drawn.
void PreviewPicture::Work::follow_wave(bool moving) {
  if (setup_.wave == nullptr) {
    return;
  }
  if (setup_.wave->state() == VisualiserHost::State::Failed) {
    wave_frame_.number = 0;
    return;
  }
  if (given_.playing.playing) {
    setup_.wave->set_position(given_.playing.position);
  }
  setup_.wave->set_idle(!moving && Clock::now() - last_moved_ >= kCopyIdleAfter);
  (void)setup_.wave->latest(wave_frame_.number, wave_frame_);
}

// The composed picture into the swap chain, and shown (the compositor scales it into place).
bool PreviewPicture::Work::show(ID3D11Texture2D& picture) {
  ComPtr<ID3D11Texture2D> buffer;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  if (chain_->GetBuffer(0, IID_ID3D11Texture2D, reinterpret_cast<void**>(buffer.GetAddressOf())) < 0) {
    return false;
  }
  context_->CopyResource(buffer.Get(), &picture);
  if (chain_->Present(0, 0) < 0) {
    return false;
  }
  present_ = false;
  return true;
}

// The picture could not be made or shown: everything made again a moment later - the device
// too if it was lost - until that failed a few times in a row.
void PreviewPicture::Work::lost(std::string_view what) {
  const bool removed = device_ != nullptr && device_->GetDeviceRemovedReason() != S_OK;
  failed_at_ = Clock::now();
  if (++tries_ >= kMostTries) {
    (void)fail(std::format(L"The preview's picture could not be made ({} times in a row).", kMostTries));
    return;
  }
  VideoBoard::instance().add_event(
      std::format("Preview: {}{}; made again", what, removed ? " (the graphics device was lost)" : ""));
  if (removed) {
    let_go_graphics();
  } else {
    let_go_picture();
  }
}

// Before each wait: the pictures' rate, and whether the copy idles - showing the cast's own
// pictures, or still for a while (nothing asked of it).
void PreviewPicture::Work::pace(bool moving) {
  const Clock::time_point now = Clock::now();
  if (moving) {
    last_moved_ = now;
  }
  if (setup_.place == Place::Copy && setup_.copy != nullptr && !stand_in_) {
    setup_.copy->set_idle(tapping_ || whole_ || (!moving && now - last_moved_ >= kCopyIdleAfter));
  }
  if (whole_) {
    pacer_->set_rate(moving ? setup_.pictures_per_second : kStillPicturesPerSecond);
    return;
  }
  // Moving pictures in the visualizer's place: the full rate. Only the layout moving: a few
  // (the bar, the times) - unless the Timeline's cases move. A new size waiting: soon.
  const bool place_moves = setup_.place != Place::Window || stand_in_;
  const bool layout_moves = composer_ != nullptr && composer_->moving();
  int rate = kStillPicturesPerSecond;
  if (moving) {
    rate = place_moves || layout_moves ? setup_.pictures_per_second : kLayoutPicturesPerSecond;
  }
  // A new track: its cover and band are taken as they come, not at the next slow look (they
  // waited up to 250 ms with a hosted window in the place, 2026-12-08).
  if (!same(wanted_, composed_) || rebuild_ || now - learned_at_ < kNewTrackQuick) {
    rate = setup_.pictures_per_second;
  }
  pacer_->set_rate(rate);
}

void PreviewPicture::Work::note_shown(bool moving) {
  const Clock::time_point now = Clock::now();
  if (moving && last_shown_ != Clock::time_point{}) {
    const Clock::duration gap = now - last_shown_;
    ++shown_;
    late_ += gap >= period_ * 2 ? 1 : 0;
    longest_ = std::max(longest_, gap);
  }
  last_shown_ = moving ? now : Clock::time_point{};
}

void PreviewPicture::relayout(const layout::LayoutChoice& choice) {
  const MutexLock lock(mutex_);
  relayout_ = choice;
}

std::optional<layout::LayoutChoice> PreviewPicture::take_relayout() {
  const MutexLock lock(mutex_);
  return std::exchange(relayout_, std::nullopt);
}

PreviewPicture::PreviewPicture(PictureSetup setup)
    : setup_(std::move(setup)),
      quit_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
      nudge_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
  {
    const MutexLock lock(mutex_);
    given_.client = setup_.client;
    given_.playing = setup_.playing;
    given_.read_at = Clock::now();
  }
  if (quit_ == nullptr || nudge_ == nullptr) {
    fail(L"The preview's thread could not be started.");
    return;
  }
  thread_ = std::thread([this] { run(); });
}

PreviewPicture::~PreviewPicture() {
  quitting_.store(true);
  if (quit_ != nullptr) {
    SetEvent(quit_);
  }
  if (thread_.joinable()) {
    thread_.join();
  }
  if (setup_.place == Place::Copy) {
    CastTap::instance().unwant();
  }
  for (HANDLE handle : {nudge_, quit_}) {
    if (handle != nullptr) {
      CloseHandle(handle);
    }
  }
}

void PreviewPicture::run() {
  name_this_thread(L"foo_out_chromecast: preview");
  // Below the player's own threads, as the cast's picture threads are: the preview never takes
  // a processor from the user interface.
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  Work work(*this);  // (made, used and let go on this thread)
  work.run();
}

void PreviewPicture::set_playing(const Playing& playing) {
  const Clock::time_point now = Clock::now();
  bool changed = false;
  {
    const MutexLock lock(mutex_);
    changed = playing.track != given_.playing.track || playing.playing != given_.playing.playing ||
              playing.paused != given_.playing.paused;
    given_.playing = playing;
    given_.read_at = now;
  }
  if (changed) {
    SetEvent(nudge_);  // a new track, or playing or paused: shown now, not at the next picture's moment
  }
}

void PreviewPicture::set_client(SIZE client) {
  {
    const MutexLock lock(mutex_);
    if (same(client, given_.client)) {
      return;
    }
    given_.client = client;
  }
  SetEvent(nudge_);  // placed again now, not at the next picture's moment
}

std::wstring PreviewPicture::problem() const {
  const MutexLock lock(mutex_);
  return problem_;
}

void PreviewPicture::take(Given& out) const {
  const MutexLock lock(mutex_);
  out = given_;
}

void PreviewPicture::fail(const std::wstring& why) {
  {
    const MutexLock lock(mutex_);
    problem_ = why;
  }
  broken_.store(true);
  InvalidateRect(setup_.window, nullptr, FALSE);  // the UI thread says why
}

}  // namespace foc::preview
