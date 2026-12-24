#include "copy_graphics.h"

#include <SDK/foobar2000.h>

#include <d2d1_1.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dwmapi.h>
#include <dxgi1_3.h>
#include <intrin.h>
#include <winternl.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "capture/d2d_target_proxy.h"
#include "capture/gl_interop.h"
#include "capture/gl_readback.h"
#include "component/video/pacing/copy_time.h"
#include "component/video/video_board.h"
#include "core/attributes.h"
#include "core/diagnostics/holdings.h"
#include "core/diagnostics/resource_ledger.h"
#include "core/sync.h"
#include "core/timing/delays.h"
#include "core/timing/let_go_timer.h"
#include "core/video/gpu/canvas_card.h"
#include "core/video/gpu/shared_pictures.h"
#include "core/video/host/import_redirect.h"
#include "core/video/host/scroll_area.h"
#include "core/video/host/step_rules.h"

namespace foc {
namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

// Entries copied from an object's table of functions: more than the largest of the
// interfaces concerned has. Direct2D's render target is one table from ID2D1RenderTarget to
// ID2D1DeviceContext7 - 123 entries on Windows 11. 64 were copied until 2026-12-05: a
// visualizer drawing text through ID2D1DeviceContext7 called past them (the built-in
// Spectrum, once given a font: its frequency labels). Later Windows adds more, so room for
// 512, copied as far as the original table's memory reaches (private_table).
constexpr std::size_t kTableEntries = 512;
constexpr std::size_t kTableSlots = kTableEntries + 1;  // and the original table's address
constexpr std::size_t kRelease = 2;                     // IUnknown's
// Positions in the tables (IDXGIFactory2, IDXGISwapChain1).
constexpr std::size_t kCreateSwapChainForHwnd = 15;
constexpr std::size_t kCreateSwapChainForComposition = 24;
constexpr std::size_t kRegisterOcclusionStatusWindow = 21;
constexpr std::size_t kRegisterOcclusionStatusEvent = 22;
constexpr std::size_t kUnregisterOcclusionStatus = 23;
constexpr std::size_t kPresent = 8;
constexpr std::size_t kPresent1 = 22;
// (ID2D1Factory, ID2D1HwndRenderTarget)
constexpr std::size_t kCreateHwndRenderTarget = 14;
constexpr std::size_t kCreateDCRenderTarget = 16;
constexpr std::size_t kFlush = 42;
constexpr std::size_t kEndDraw = 49;
constexpr std::size_t kCheckWindowState = 57;
// Staging textures per swap chain: a picture is read back two presents after it was
// copied, when the graphics card has long finished the copy.
constexpr std::size_t kStagingSlots = 3;
constexpr UINT kPresentTestOnly = DXGI_PRESENT_TEST;

// Signalled when a window stops being idle, so that a draw held for idling goes at once.
class Wake {
 public:
  Wake() : event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
  [[nodiscard]] bool idle() const noexcept { return idle_.load(std::memory_order_relaxed); }
  void set_idle(bool idle) noexcept {
    idle_.store(idle, std::memory_order_relaxed);
    if (idle) {
      ResetEvent(event_);
    } else {
      SetEvent(event_);
    }
  }
  ~Wake() {
    if (event_ != nullptr) {
      CloseHandle(event_);
    }
  }
  Wake(const Wake&) = delete;
  Wake& operator=(const Wake&) = delete;
  Wake(Wake&&) = delete;
  Wake& operator=(Wake&&) = delete;
  [[nodiscard]] HANDLE get() const noexcept { return event_; }

 private:
  HANDLE event_;
  std::atomic<bool> idle_{false};
  resources::Counted<resources::Kind::Wake> counted_;
};

// Frames on demand (a stepped sink): its visualizer draws one picture for each one asked
// for, and is held between them. Shared with the threads that draw for the sink.
class Steps {
 public:
  Steps()
      : event_(CreateEventW(nullptr, FALSE, FALSE, nullptr)),
        turns_{CreateEventW(nullptr, TRUE, FALSE, nullptr), CreateEventW(nullptr, TRUE, FALSE, nullptr)} {}
  ~Steps() {
    for (HANDLE handle : {event_, turns_.at(0), turns_.at(1)}) {
      if (handle != nullptr) {
        CloseHandle(handle);
      }
    }
  }
  Steps(const Steps&) = delete;
  Steps& operator=(const Steps&) = delete;
  Steps(Steps&&) = delete;
  Steps& operator=(Steps&&) = delete;

  [[nodiscard]] bool on() const noexcept { return on_.load(std::memory_order_relaxed); }
  // (Either way a held draw looks again.)
  void set_on(bool on) noexcept {
    on_.store(on, std::memory_order_relaxed);
    SetEvent(event_);
  }
  std::uint64_t ask() noexcept {
    const std::uint64_t number = asked_.fetch_add(1, std::memory_order_relaxed) + 1;
    ResetEvent(turn(number + 1));
    SetEvent(turn(number));
    SetEvent(event_);
    return number;
  }
  [[nodiscard]] std::uint64_t asked() const noexcept { return asked_.load(std::memory_order_relaxed); }
  // The ask the last picture taken was drawn for.
  [[nodiscard]] std::uint64_t answered() const noexcept { return answered_.load(std::memory_order_relaxed); }
  void answer(std::uint64_t ask) noexcept { answered_.store(ask, std::memory_order_relaxed); }
  // Signalled once for each ask (and each change of on()): a held draw looks again.
  [[nodiscard]] HANDLE event() const noexcept { return event_; }
  // Signalled from the ask after number `seen` on (until the one after that): for any
  // number of threads pausing until a picture is next asked for.
  [[nodiscard]] HANDLE next_ask(std::uint64_t seen) const noexcept { return turn(seen + 1); }

 private:
  // Asks take turns at two events: an ask signals its own and resets the next one's.
  [[nodiscard]] HANDLE turn(std::uint64_t number) const noexcept {
    return (number & 1U) != 0 ? std::get<1>(turns_) : std::get<0>(turns_);
  }

  HANDLE event_;
  std::array<HANDLE, 2> turns_;
  std::atomic<bool> on_{false};
  std::atomic<std::uint64_t> asked_{0};
  std::atomic<std::uint64_t> answered_{0};
  resources::Counted<resources::Kind::Steps> counted_;
};

struct Sink {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  PictureSink* sink = nullptr;
  bool idle = false;             // nothing is being cast: its visualizer is held back (set_picture_idle)
  std::shared_ptr<Wake> wake;    // made with the sink
  std::shared_ptr<Steps> steps;  // made with the sink: frames on demand
  Clock::duration every{};       // how often a picture is wanted
  // When the next picture is wanted (set_picture_due); none: pictures are taken every
  // `every` from whenever the visualizer presents.
  Clock::time_point next_due;
  // When a picture last came from the graphics card (a present, a Direct2D target):
  // painting with GDI meanwhile is not the picture.
  std::chrono::steady_clock::time_point last_drawn;
};
// How long a picture from the graphics card counts as the window's picture.
constexpr std::chrono::milliseconds kDrawnLasts{250};

struct Chain {
  void** original = nullptr;     // the object's own table of functions
  void** table = nullptr;        // the private one it was given
  Clock::time_point last_taken;  // the last picture taken from it
  Clock::time_point last_drawn;  // the last picture it finished
  // A Direct2D target of ours over this texture (on the encoder's card) stands in for the
  // visualizer's window target: its pictures are shared from here (no reading back).
  ComPtr<ID3D11Texture2D> own_texture;
  // For a sink with due times: when the visualizer was let go to draw, and how long it
  // takes from then to its present (learned), so that it is let go that much early.
  Clock::time_point released;
  Clock::duration lead = std::chrono::milliseconds(4);
  // Frames on demand: the ask (Steps) it was last let go to draw for.
  std::uint64_t let_go_for = 0;
  HWND window = nullptr;    // null for a swap chain made for composition
  HWND drew_for = nullptr;  // the hosted window whose sink it last drew for (forget_pictures_of)
  ComPtr<ID3D11DeviceContext> context;
  std::array<ComPtr<ID3D11Texture2D>, kStagingSlots> staging;
  std::array<bool, kStagingSlots> pending{};
  std::array<Clock::time_point, kStagingSlots> finished{};  // when each slot's picture was presented
  std::size_t next = 0;
  UINT width = 0;  // of the staging textures / readable bitmaps
  UINT height = 0;
  // The size it last drew at (on every path): a swap chain without a window of its own
  // is matched to its sink by it.
  UINT drawn_width = 0;
  UINT drawn_height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  // For a Direct2D target: bitmaps the processor can read, filled on the graphics card.
  std::array<ComPtr<ID2D1Bitmap1>, kStagingSlots> readable;
  // Pictures handed over on the graphics card (zero copy), when the sink takes them there.
  video::SharedPictureRing shared;
  std::optional<std::uint64_t> card;  // the card the swap chain's device is on
  bool card_known = false;
  bool cannot_share = false;  // its device could not make shared textures
  resources::Counted<resources::Kind::Surface> counted;
};

// Where a hosted window's painting goes instead of the screen: a memory device context
// over a bitmap of ours, kept from one paint to the next (a paint may redraw only part).
class Canvas {
  resources::Counted<resources::Kind::Canvas> counted_;

 public:
  Canvas() = default;
  Canvas(const Canvas&) = delete;
  Canvas& operator=(const Canvas&) = delete;
  Canvas(Canvas&&) = delete;
  Canvas& operator=(Canvas&&) = delete;
  ~Canvas() { release(); }

  // Ready for a window client area this size; false if it could not be made.
  bool fit(int width, int height) {
    if (memory_ != nullptr && width == width_ && height == height_) {
      return true;
    }
    release();
    card_.everything();
    BITMAPINFO format{};
    format.bmiHeader.biSize = sizeof(format.bmiHeader);
    format.bmiHeader.biWidth = width;
    format.bmiHeader.biHeight = -height;  // top row first
    format.bmiHeader.biPlanes = 1;
    format.bmiHeader.biBitCount = kBitsPerPixel;
    format.bmiHeader.biCompression = BI_RGB;
    bitmap_ = CreateDIBSection(nullptr, &format, DIB_RGB_COLORS, &bits_, nullptr, 0);
    memory_ = CreateCompatibleDC(nullptr);
    if (bitmap_ == nullptr || memory_ == nullptr || bits_ == nullptr) {
      release();
      return false;
    }
    previous_ = SelectObject(memory_, bitmap_);
    width_ = width;
    height_ = height;
    return true;
  }

  [[nodiscard]] HDC memory() const noexcept { return memory_; }
  // When its last picture was taken.
  [[nodiscard]] Clock::time_point last_taken() const noexcept { return last_taken_; }
  void set_last_taken(Clock::time_point when) noexcept { last_taken_ = when; }
  [[nodiscard]] const std::byte* bits() const noexcept { return static_cast<const std::byte*>(bits_); }
  [[nodiscard]] int width() const noexcept { return width_; }
  [[nodiscard]] int height() const noexcept { return height_; }
  // The device context the paint was given, while it lasts.
  [[nodiscard]] HDC real() const noexcept { return real_; }
  void set_real(HDC real) noexcept { real_ = real; }
  // Frames on demand: the ask (Steps) its painter was last let go to paint for.
  [[nodiscard]] std::uint64_t& let_go_for() noexcept FOC_LIFETIMEBOUND { return let_go_for_; }
  // Its mirror on the graphics card (told what is painted and scrolled here).
  [[nodiscard]] CanvasCard& card() noexcept FOC_LIFETIMEBOUND { return card_; }

 private:
  static constexpr WORD kBitsPerPixel = 32;

  void release() noexcept {
    if (memory_ != nullptr) {
      if (previous_ != nullptr) {
        SelectObject(memory_, previous_);
      }
      DeleteDC(memory_);
    }
    if (bitmap_ != nullptr) {
      DeleteObject(bitmap_);
    }
    memory_ = nullptr;
    bitmap_ = nullptr;
    previous_ = nullptr;
    bits_ = nullptr;
    width_ = 0;
    height_ = 0;
  }

  Clock::time_point last_taken_;
  std::uint64_t let_go_for_ = 0;
  CanvasCard card_;
  HDC real_ = nullptr;
  HDC memory_ = nullptr;
  HBITMAP bitmap_ = nullptr;
  HGDIOBJ previous_ = nullptr;
  void* bits_ = nullptr;
  int width_ = 0;
  int height_ = 0;
};

void let_go_idle_devices();

class Registry {
 public:
  // Never destroyed: what it holds (devices' contexts, textures, shared handles) must
  // not be let go while the process exits - by then the graphics driver's own threads
  // are gone, and a driver waiting for them spins forever (seen with Intel's). It is
  // let go at quit instead (release_copy_graphics); the system takes the rest.
  static Registry& instance() {
    static auto* const registry = new Registry();  // NOLINT(cppcoreguidelines-owning-memory)
    return *registry;
  }

  // Held while a picture is handed to a sink (and while a sink is removed), never
  // while anything else is called; taken before `mutex` when both are.
  Mutex taking;
  // Held only briefly, for the tables below: never while Direct2D, Direct3D or the
  // visualizer is called (their own locks may be held by a thread that asks us
  // something, which takes this one).
  Mutex mutex;
  std::map<HWND, Sink> sinks FOC_GUARDED_BY(mutex);
  std::map<const void*, std::unique_ptr<Chain>> chains FOC_GUARDED_BY(mutex);
  // OpenGL contexts of visualizers (keyed by HGLRC; their Chain is in `chains` by the
  // same key): pictures taken at SwapBuffers. Their interop is used on the context's
  // thread only.
  struct GlTarget {
    HDC dc = nullptr;                    // what the context draws to
    HWND window = nullptr;               // its window
    int pixel_format = 0;                // and that window's pixel format
    std::unique_ptr<GlInterop> interop;  // the texture its pictures go into
    bool failed = false;                 // the interop cannot be had (said once)
    resources::Counted<resources::Kind::GlTarget> counted;
    // Without the interop: its pictures read into memory through pixel buffers.
    std::unique_ptr<GlReadback> readback;
    bool unreadable = false;  // nor that (said once): its window is read
    bool no_direct = false;   // the interop will not draw into the shared ring's textures
  };
  std::map<HGLRC, std::unique_ptr<GlTarget>> gl_targets FOC_GUARDED_BY(mutex);
  // A factory's own table of functions, and the private one it was given.
  struct Factory {
    void** original = nullptr;
    void** table = nullptr;
  };
  std::map<const void*, Factory> factories FOC_GUARDED_BY(mutex);
  // The private tables, kept for as long as foobar2000 runs: the objects using them
  // may live that long.
  std::vector<std::unique_ptr<std::array<void*, kTableSlots>>> tables FOC_GUARDED_BY(mutex);
  GraphicsFigures figures FOC_GUARDED_BY(mutex);
  // How often a picture is wanted (the most frequent of the sinks).
  Clock::duration every FOC_GUARDED_BY(mutex) = kSixtyAsecond;
  std::map<HWND, std::unique_ptr<Canvas>> canvases FOC_GUARDED_BY(mutex);  // per painting window
  // A graphics device per card for Direct2D visualizers drawing there (proxies).
  std::map<std::uint64_t, ComPtr<ID3D11Device>> devices FOC_GUARDED_BY(mutex);
  // When no picture is captured any more: the devices go after delays' CardDevice wait
  // (they were kept for the process's life, and the driver's buffers with them).
  LetGoTimer device_wait{[] { let_go_idle_devices(); }};
  // Each copy's stand-in for foobar2000's main window (a copy per hosted element: the visualizer,
  // the seek bar's), told to be on show. Copies are never let go: nor are these.
  std::vector<HWND> main_windows FOC_GUARDED_BY(mutex);
};

// The sink of a hosted window, `window` or one of its ancestors.
Sink* sink_of(Registry& registry FOC_LIFETIMEBOUND, HWND window) FOC_REQUIRES(registry.mutex) {
  for (HWND at = window; at != nullptr; at = GetParent(at)) {
    const auto found = registry.sinks.find(at);
    if (found != registry.sinks.end()) {
      return &found->second;
    }
  }
  return nullptr;
}

// The hosted window `window` is in (itself or an ancestor); null if none.
HWND hosted_root(const Registry& registry, HWND window FOC_LIFETIMEBOUND) FOC_REQUIRES(registry.mutex) {
  for (HWND at = window; at != nullptr; at = GetParent(at)) {
    if (registry.sinks.contains(at)) {
      return at;
    }
  }
  return nullptr;
}

// The sink whose window is this size: for a swap chain that has no window.
Sink* sink_of_size(Registry& registry, UINT width, UINT height) FOC_REQUIRES(registry.mutex) {
  for (auto& [window, sink] : registry.sinks) {
    if (sink.width == width && sink.height == height && sink.sink != nullptr) {
      return &sink;
    }
  }
  return nullptr;
}

// The hosted window `sink` is of.
HWND window_of(const Registry& registry, const Sink& sink) FOC_REQUIRES(registry.mutex) {
  for (const auto& [window, candidate] : registry.sinks) {
    if (&candidate == &sink) {
      return window;
    }
  }
  return nullptr;
}

// Windows' COM objects are reached through their tables of functions; giving one
// object a table of its own, and calling the functions it replaces, means casting
// between those tables and function pointers. This is the whole point of the code
// below, so the rules against it are lifted here.
// NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-owning-memory)

// How many entries of a table of functions can be read: as far as its memory reaches, at
// most kTableEntries (entries beyond the table's own end are copied but never called).
std::size_t readable_entries(void* const* table) noexcept {
  MEMORY_BASIC_INFORMATION memory{};
  if (VirtualQuery(static_cast<const void*>(table), &memory, sizeof(memory)) == 0 ||
      memory.State != MEM_COMMIT) {
    return 0;
  }
  const auto* end = static_cast<const std::byte*>(memory.BaseAddress) + memory.RegionSize;
  const auto left = static_cast<std::size_t>(end - reinterpret_cast<const std::byte*>(table)) / sizeof(void*);
  return std::min(left, kTableEntries);
}

// Gives `object` its own copy of its table of functions; returns the original.
void** private_table(Registry& registry, void* object) FOC_REQUIRES(registry.mutex) {
  auto** slot = static_cast<void***>(object);
  void** original = *slot;
  auto table = std::make_unique<std::array<void*, kTableSlots>>();  // (zeros past what is copied)
  std::copy_n(original, readable_entries(original), table->begin());
  table->back() = static_cast<void*>(original);  // (see original_table)
  *slot = table->data();
  registry.tables.push_back(std::move(table));
  return original;
}

// The table of functions `object` had before it was given a private one: kept in the
// private table's last slot, so that it is at hand whatever has become of our own
// records of the object.
void** original_table(void* object) noexcept {
  return static_cast<void**>((*static_cast<void***>(object))[kTableEntries]);
}

using ReleaseFunction = ULONG(STDMETHODCALLTYPE*)(IUnknown*);

// A watched object is let go of by one of its owners. When that was the last one, what
// was kept for it goes with it: the staging and shared textures, and with them the
// visualizer's own graphics device, which they held for as long as foobar2000 ran
// (measured: 30 MB and 70 handles for every cast).
ULONG STDMETHODCALLTYPE release_watched(IUnknown* object) {
  void* const* const table = *reinterpret_cast<void***>(object);
  const ULONG left = reinterpret_cast<ReleaseFunction>(original_table(object)[kRelease])(object);
  if (left != 0) {
    return left;
  }
  // The object is gone - only its address is used from here (another may live there
  // already: then the table differs, and that one's records stay).
  std::unique_ptr<Chain> gone;
  {
    Registry& registry = Registry::instance();
    const MutexLock lock(registry.mutex);
    const auto found = registry.chains.find(object);
    if (found != registry.chains.end() && found->second->table == table) {
      gone = std::move(found->second);
      registry.chains.erase(found);
      ++registry.figures.let_go;
    }
  }
  return 0;  // (`gone` is let go of here, outside the lock)
}

// Where a picture of `window` (or, for one without a window, of this size) goes;
// null if nowhere. `drawn`: it comes from the graphics card.
PictureSink* sink_for(Registry& registry, HWND window, UINT width, UINT height, bool drawn)
    FOC_REQUIRES(registry.mutex) {
  Sink* sink = window != nullptr ? sink_of(registry, window) : sink_of_size(registry, width, height);
  if (sink == nullptr || sink->sink == nullptr) {
    return nullptr;
  }
  if (drawn) {
    sink->last_drawn = Clock::now();
  }
  return sink->sink;
}

bool has_sink(Registry& registry, HWND window, UINT width, UINT height) FOC_EXCLUDES(registry.mutex) {
  const MutexLock lock(registry.mutex);
  if (sink_for(registry, window, width, height, false) != nullptr) {
    return true;
  }
  ++registry.figures.unmatched;
  return false;
}

struct Finished {
  HWND window = nullptr;
  const std::byte* pixels = nullptr;
  std::uint32_t pitch = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  bool red_first = false;
  bool drawn = true;           // from the graphics card (not GDI painting)
  Clock::time_point finished;  // the visualizer finished it
  Clock::time_point started;   // taking it began
};

// One more picture taken, and how long taking it took.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a process-wide note
std::atomic<PictureRoute> g_route{PictureRoute::None};  // of the latest picture handed over
void note_route(PictureRoute route) noexcept {
  g_route.store(route, std::memory_order_relaxed);
}

void count_taken(Registry& registry, Clock::time_point started) FOC_REQUIRES(registry.mutex) {
  constexpr std::uint32_t kMicrosPerSecond = 1000000;
  ++registry.figures.captured;
  registry.figures.longest_capture_us =
      std::max(registry.figures.longest_capture_us,
               static_cast<std::uint32_t>(std::min<long long>(
                   std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count(),
                   kMicrosPerSecond)));
}

// Hands a finished picture to its window's sink.
void hand_over(Registry& registry, const Finished& picture) FOC_EXCLUDES(registry.mutex, registry.taking) {
  const MutexLock taking(registry.taking);
  PictureSink* sink = nullptr;
  {
    const MutexLock lock(registry.mutex);
    sink = sink_for(registry, picture.window, picture.width, picture.height, picture.drawn);
    if (sink == nullptr) {
      ++registry.figures.unmatched;
      return;
    }
  }
  sink->take(picture.pixels, picture.pitch, picture.width, picture.height, picture.red_first,
             picture.finished, picture.started);
  const MutexLock lock(registry.mutex);
  count_taken(registry, picture.started);
}

// Why a picture that could have stayed on the card did not (kept in share_refused).
enum class ShareRefused : std::uint8_t {
  OtherCard = 1,  // the visualizer draws on another card than the encoder's
  NoSharing = 2,  // its device could not make shared textures
};

void refused(Registry& registry, ShareRefused why, HRESULT result) FOC_EXCLUDES(registry.mutex) {
  const MutexLock lock(registry.mutex);
  registry.figures.share_refused = static_cast<std::uint32_t>(why);
  registry.figures.share_result = static_cast<std::uint32_t>(result);
}

// Hands a picture left on the graphics card to its window's sink.
// `drawn`: by the graphics card (a painted canvas mirrored there is not: see Finished).
void hand_over_shared(Registry& registry, HWND window, UINT width, UINT height,
                      const video::SharedPicture& picture, Clock::time_point started, bool drawn = true)
    FOC_EXCLUDES(registry.mutex, registry.taking) {
  const MutexLock taking(registry.taking);
  PictureSink* sink = nullptr;
  {
    const MutexLock lock(registry.mutex);
    sink = sink_for(registry, window, width, height, drawn);
    if (sink == nullptr) {
      ++registry.figures.unmatched;
      return;
    }
  }
  sink->take_shared(picture, started);
  const MutexLock lock(registry.mutex);
  ++registry.figures.shared;
  count_taken(registry, started);
}

// The card the sink of `window` (or of this size) takes pictures on, if any.
std::optional<std::uint64_t> card_wanted(Registry& registry, HWND window, UINT width, UINT height)
    FOC_EXCLUDES(registry.mutex, registry.taking) {
  const MutexLock taking(registry.taking);
  const PictureSink* sink = nullptr;
  {
    const MutexLock lock(registry.mutex);
    sink = sink_for(registry, window, width, height, false);
  }
  return sink == nullptr ? std::nullopt : sink->shared_card();
}

// The finished picture handed over on the graphics card (zero copy), when its sink
// takes pictures there and the swap chain's device is on that card. False: it goes the
// in-memory way. On the presenting thread; no lock held.
bool share(Registry& registry, ID3D11Texture2D& back, const D3D11_TEXTURE2D_DESC& description, Chain& state,
           Clock::time_point started) FOC_EXCLUDES(registry.mutex, registry.taking) {
  if (state.cannot_share) {
    return false;
  }
  const std::optional<std::uint64_t> wanted =
      card_wanted(registry, state.window, description.Width, description.Height);
  if (!wanted) {
    return false;
  }
  if (!state.card_known) {
    ComPtr<ID3D11Device> device;
    back.GetDevice(&device);
    state.card = video::card_of(*device.Get());
    state.card_known = true;
    const MutexLock lock(registry.mutex);
    registry.figures.drawn_card = state.card.value_or(0);
  }
  if (state.card != wanted) {
    refused(registry, ShareRefused::OtherCard, S_OK);
    return false;
  }
  const std::optional<video::SharedPicture> picture = state.shared.put(back);
  if (!picture) {
    state.cannot_share = state.shared.broken();
    if (state.cannot_share) {
      refused(registry, ShareRefused::NoSharing, S_OK);
    }
    return !state.cannot_share;  // no texture free just then: this picture is skipped
  }
  hand_over_shared(registry, state.window, description.Width, description.Height, *picture, started);
  return true;
}

// This thread draws for a sink whose frames are made on demand (defined with the waits).
bool stepping() noexcept;

// Copies the finished picture into the staging ring, and hands the picture copied two
// presents ago to the window's sink. On the presenting thread; no lock held.
void capture(Registry& registry, const ComPtr<ID3D11Texture2D>& back, Chain& state)
    FOC_EXCLUDES(registry.mutex) {
  const Clock::time_point started = Clock::now();
  D3D11_TEXTURE2D_DESC description{};
  back->GetDesc(&description);
  const bool red_first = description.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
  if (description.SampleDesc.Count != 1 || (description.Format != DXGI_FORMAT_B8G8R8A8_UNORM && !red_first)) {
    return;
  }
  state.drawn_width = description.Width;
  state.drawn_height = description.Height;
  if (!has_sink(registry, state.window, description.Width, description.Height)) {
    return;
  }
  if (share(registry, *back.Get(), description, state, started)) {
    note_route(PictureRoute::Direct3dShared);
    return;
  }
  if (state.context == nullptr || state.width != description.Width || state.height != description.Height ||
      state.format != description.Format) {
    ComPtr<ID3D11Device> device;
    back->GetDevice(&device);
    device->GetImmediateContext(state.context.ReleaseAndGetAddressOf());
    D3D11_TEXTURE2D_DESC staging = description;
    staging.Usage = D3D11_USAGE_STAGING;
    staging.BindFlags = 0;
    staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging.MiscFlags = 0;
    staging.MipLevels = 1;
    staging.ArraySize = 1;
    for (std::size_t slot = 0; slot < kStagingSlots; ++slot) {
      state.staging.at(slot).Reset();
      state.pending.at(slot) = false;
      if (device->CreateTexture2D(&staging, nullptr, state.staging.at(slot).GetAddressOf()) < 0) {
        state.context.Reset();
        return;
      }
    }
    state.width = description.Width;
    state.height = description.Height;
    state.format = description.Format;
  }
  state.context->CopyResource(state.staging.at(state.next).Get(), back.Get());
  state.pending.at(state.next) = true;
  state.finished.at(state.next) = started;
  // Read two presents on, when the card has long finished the copy - but frames on
  // demand are read at once (the read waits for the card): the picture asked for is
  // this one, and no other present follows until it has been handed over.
  const std::size_t copied = state.next;
  state.next = (state.next + 1) % kStagingSlots;
  const std::size_t oldest = stepping() ? copied : state.next;
  if (!state.pending.at(oldest)) {
    return;
  }
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (state.context->Map(state.staging.at(oldest).Get(), 0, D3D11_MAP_READ, 0, &mapped) < 0) {
    return;
  }
  note_route(PictureRoute::Direct3dReadback);
  hand_over(registry, Finished{.window = state.window,
                               .pixels = static_cast<const std::byte*>(mapped.pData),
                               .pitch = mapped.RowPitch,
                               .width = state.width,
                               .height = state.height,
                               .red_first = red_first,
                               .drawn = true,
                               .finished = state.finished.at(oldest),
                               .started = started});
  state.context->Unmap(state.staging.at(oldest).Get(), 0);
  state.pending.at(oldest) = false;
}

// The state of a watched object, counting one more picture; null if not watched. The
// state lives as long as the object (it goes only when a new object is watched at the
// same address).
struct Watched {
  Chain* state = nullptr;
  bool due = false;  // a picture is wanted from this one now
};

// Frames on demand (see want_frames_quickly).
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): process-wide switches
std::atomic<double> g_picture_speed{1.0};
std::atomic<bool> g_canvas_on_card{true};     // (set_canvas_on_card)
std::atomic<bool> g_gl_direct{false};         // (set_gl_direct)
std::atomic<bool> g_gl_interop{true};         // (set_gl_interop)
thread_local bool t_draws = false;            // this thread presents hosted pictures
thread_local std::shared_ptr<Wake> t_wake;    // of the sink it draws for (idling)
thread_local std::shared_ptr<Steps> t_steps;  // of the sink it draws for (frames on demand)
thread_local HANDLE t_next_ask = nullptr;     // frames on demand: what a pause "until the next ask" waits for
thread_local std::uint64_t t_short_for = 0;   // the ask this thread's short pauses were last for
thread_local std::uint32_t t_shorts = 0;      // and how many in a row
thread_local std::uint64_t t_vain_for = 0;    // the ask this thread was last told unanswerable for
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
// While idle, a drawing thread's pause between frames is held this much longer.
constexpr DWORD kIdleHoldMs = 5000;
constexpr DWORD kFrameWaitMs = 50;
// A visualizer draws at most this many pictures for each one taken (more is spinning).
constexpr double kDrawsPerPicture = 2.0;

// This thread draws for a sink whose frames are made on demand.
bool stepping() noexcept {
  return t_steps != nullptr && t_steps->on();
}

// A wait of this thread that is a visualizer's pause between frames, to be cut short now
// (catching up: the clock runs faster than real time).
bool cut_short(DWORD milliseconds) noexcept {
  constexpr double kRealTime = 1.01;
  return milliseconds != 0 && milliseconds <= kFrameWaitMs && t_draws &&
         g_picture_speed.load(std::memory_order_relaxed) > kRealTime;
}

// Frames on demand: what becomes of a pause between frames (a wait of 50 ms or less) on
// a thread that draws for a stepped sink.
enum class Pause : std::uint8_t {
  AsAsked,       // not such a pause
  Short,         // a picture is wanted: half a millisecond at most
  UntilNextAsk,  // none is: it lasts as asked, but ends when a picture is next asked for (t_next_ask)
};
// One more short pause in a row for the latest ask (each lasts longer: step_rules.h).
void count_short(std::uint64_t asked) noexcept {
  t_shorts = t_short_for == asked ? t_shorts + 1 : 0;
  t_short_for = asked;
}

// While a picture is wanted every pause is short - not over at once: a thread that goes
// round without drawing (one that only sets another to draw, like the Spectrum
// Analyzer's, or a visualizer with nothing to draw) must not spin, and "at once, a few
// times" runs out just when the thread it waits for is still busy.
Pause step_pause(DWORD milliseconds) noexcept {
  if (milliseconds == 0 || milliseconds > kFrameWaitMs || !t_draws || !stepping()) {
    return Pause::AsAsked;
  }
  const std::uint64_t asked = t_steps->asked();
  if (t_vain_for != asked &&
      video::step_rules::pause(asked, t_steps->answered()) == video::step_rules::Pause::Short) {
    count_short(asked);  // (how many in a row for this ask: each lasts longer)
    return Pause::Short;
  }
  t_next_ask = t_steps->next_ask(asked);  // (none is wanted: none drawn, or none to come)
  return Pause::UntilNextAsk;
}

// This thread's precise timer (the system's own tick may be 15.6 ms): one a thread,
// made at its first wait and closed when the thread ends (a visualizer that makes a
// drawing thread for every window would else leave one behind each time).
class ThreadTimer {
 public:
  ThreadTimer() noexcept
      : handle_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                       TIMER_ALL_ACCESS)) {}
  ~ThreadTimer() {
    if (handle_ != nullptr) {
      CloseHandle(handle_);
    }
  }
  ThreadTimer(const ThreadTimer&) = delete;
  ThreadTimer& operator=(const ThreadTimer&) = delete;
  ThreadTimer(ThreadTimer&&) = delete;
  ThreadTimer& operator=(ThreadTimer&&) = delete;
  [[nodiscard]] HANDLE get() const noexcept { return handle_; }

 private:
  HANDLE handle_;
  resources::Counted<resources::Kind::Timer> counted_;
};

HANDLE precise_timer() noexcept {
  thread_local const ThreadTimer timer;
  return timer.get();
}

// A wait for any of `objects` (none: a sleep), or until `end` is signalled - WAIT_TIMEOUT then,
// as when `lasts` runs out. At most MAXIMUM_WAIT_OBJECTS - 1 objects (the caller sees to it).
DWORD wait_or_end(std::span<const HANDLE> objects, HANDLE end, DWORD lasts, BOOL alertable) noexcept {
  std::array<HANDLE, MAXIMUM_WAIT_OBJECTS> handles{};
  const auto count = static_cast<DWORD>(std::min(objects.size(), handles.size() - 1));
  std::copy_n(objects.begin(), count, handles.begin());
  handles.at(count) = end;
  const DWORD result = WaitForMultipleObjectsEx(count + 1, handles.data(), FALSE, lasts, alertable);
  return result == WAIT_OBJECT_0 + count ? WAIT_TIMEOUT : result;
}

// A short wait (half a millisecond, longer each time in a row: step_rules.h) for any of
// `objects` (none: for nothing), on this thread's precise timer (the system's own tick may
// be 15.6 ms). WAIT_TIMEOUT when the time is up.
DWORD short_wait(std::span<const HANDLE> objects, BOOL alertable) noexcept {
  HANDLE timer = precise_timer();  // NOLINT(misc-const-correctness): a handle, not a pointer to const
  LARGE_INTEGER due{};
  due.QuadPart = -video::step_rules::short_pause(t_shorts);  // from now, in 100 ns
  if (timer == nullptr || SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) == 0) {
    if (!objects.empty()) {
      return WaitForMultipleObjectsEx(static_cast<DWORD>(objects.size()), objects.data(), FALSE, 1,
                                      alertable);
    }
    return SleepEx(1, alertable) == 0 ? WAIT_TIMEOUT : WAIT_IO_COMPLETION;
  }
  return wait_or_end(objects, timer, INFINITE, alertable);
}

// Frames on demand: a pause of a thread that draws, made by code at `caller`, lets so much
// of its copy's time pass if it has not drawn since the step - it waits for its own clock
// (step_rules::waits_for_its_clock). A wait of 0 included: one that only looks. True if it
// waits in vain (no more of its time passes before the next step): a wait of 0 then
// pauses as briefly as a short pause, and never spins on a counter that stands.
bool let_its_time_pass(const void* caller, DWORD milliseconds) noexcept {
  return milliseconds <= kFrameWaitMs && t_draws && stepping() &&
         let_copy_time_pass(caller,
                            std::chrono::milliseconds(video::step_rules::time_let_pass_ms(milliseconds)));
}

// Frames on demand: this thread's visualizer waits in vain for the latest ask (let_its_time_pass):
// its sink is told so once (the frame repeats at once, PictureSink::unanswerable), and its pauses
// last until the next ask from here on (step_pause) - a wait of 0 for at most a frame's pause.
// The time a pause lasts.
DWORD vain_pause(DWORD milliseconds) noexcept {
  const std::uint64_t asked = t_steps->asked();
  if (t_vain_for != asked) {
    t_vain_for = asked;
    try {
      Registry& registry = Registry::instance();
      const MutexLock taking(registry.taking);  // the sink is not let go of meanwhile
      PictureSink* sink = nullptr;
      {
        const MutexLock lock(registry.mutex);
        for (const auto& [window, entry] : registry.sinks) {
          if (entry.steps == t_steps) {
            sink = entry.sink;
            break;
          }
        }
      }
      if (sink != nullptr) {
        sink->unanswerable(asked);
      }
    } catch (...) {  // NOLINT(bugprone-empty-catch): untold, the frame waits out its patience as before
    }
  }
  t_next_ask = t_steps->next_ask(asked);
  return milliseconds == 0 ? kFrameWaitMs : milliseconds;
}

// A visualizer's wait for any of `objects` (none: a sleep), as its pause between frames of
// `milliseconds` is to go (`caller`: whose): WAIT_TIMEOUT when the pause is over (asked for
// at the next ask). Nullopt: not such a pause - the caller waits as asked.
std::optional<DWORD> paused(std::span<const HANDLE> objects, DWORD milliseconds, BOOL alertable,
                            const void* caller) noexcept {
  if (objects.size() >= MAXIMUM_WAIT_OBJECTS) {
    return std::nullopt;  // (no room for what ends the pause)
  }
  if (let_its_time_pass(caller, milliseconds)) {
    const DWORD lasts = vain_pause(milliseconds);
    return wait_or_end(objects, t_next_ask, lasts, alertable);
  }
  switch (step_pause(milliseconds)) {
    case Pause::Short:
      return short_wait(objects, alertable);
    case Pause::UntilNextAsk:
      return wait_or_end(objects, t_next_ask, milliseconds, alertable);
    case Pause::AsAsked:
      break;
  }
  return std::nullopt;
}

// A visualizer's wait for `object`, as its pause between frames is to go (`caller`: whose).
DWORD paused_wait(HANDLE object, DWORD milliseconds, BOOL alertable, const void* caller) noexcept {
  if (const std::optional<DWORD> result = paused(std::span(&object, 1), milliseconds, alertable, caller)) {
    return *result;
  }
  return WaitForSingleObjectEx(object, cut_short(milliseconds) ? 0 : milliseconds, alertable);
}

// A visualizer's sleep, likewise. Returns SleepEx's answer.
DWORD paused_sleep(DWORD milliseconds, BOOL alertable, const void* caller) noexcept {
  if (const std::optional<DWORD> result = paused({}, milliseconds, alertable, caller)) {
    return *result == WAIT_IO_COMPLETION ? WAIT_IO_COMPLETION : 0;
  }
  return SleepEx(cut_short(milliseconds) ? 0 : milliseconds, alertable);
}

// Whether `object` is a waitable timer (asked of Windows once per handle, remembered for
// the last few on this thread): a visualizer that paces itself with one waits on it. A
// precise one (CREATE_WAITABLE_TIMER_HIGH_RESOLUTION: MilkDrop 2's) is of the kind
// "IRTimer", not "Timer" - asked for "Timer" alone, no wait for MilkDrop's was one
// (2026-12-23).
bool is_timer(HANDLE object) noexcept {
  struct Known {
    HANDLE handle = nullptr;
    bool timer = false;
  };
  constexpr std::size_t kRemembered = 4;
  thread_local std::array<Known, kRemembered> known{};
  thread_local std::size_t next = 0;
  for (const Known& entry : known) {
    if (entry.handle == object) {
      return entry.timer;
    }
  }
  using QueryObject = LONG(WINAPI*)(HANDLE, int, void*, ULONG, ULONG*);
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): GetProcAddress's untyped result
  static void* const found = [] {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll == nullptr ? nullptr : reinterpret_cast<void*>(GetProcAddress(ntdll, "NtQueryObject"));
  }();
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  bool timer = false;
  if (found != nullptr) {
    // OBJECT_TYPE_INFORMATION: its name (a counted string) first, then the name's text.
    constexpr int kTypeInformation = 2;
    constexpr std::size_t kRoom = 512;
    alignas(8) std::array<std::byte, kRoom> answer{};
    ULONG length = 0;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the function's real type
    if (reinterpret_cast<QueryObject>(found)(object, kTypeInformation, answer.data(), kRoom, &length) >= 0) {
      UNICODE_STRING name{};
      std::memcpy(&name, answer.data(), sizeof(name));
      const std::wstring_view kind = name.Buffer != nullptr
                                         ? std::wstring_view(name.Buffer, name.Length / sizeof(wchar_t))
                                         : std::wstring_view();
      timer = kind == L"Timer" || kind == L"IRTimer";
    }
  }
  known.at(next) = Known{.handle = object, .timer = timer};
  next = (next + 1) % kRemembered;
  return timer;
}

// After a drawing thread's pause between frames: while nothing is cast, held up to half
// a second more, and let go at once when that ends. Only pure pauses - a timer that
// fired, a sleep, a short wait that ran out - never a wait that took something.
void hold_while_idle(bool pause) noexcept {
  if (!pause || !t_draws || t_wake == nullptr || !t_wake->idle()) {
    return;
  }
  WaitForSingleObject(t_wake->get(), kIdleHoldMs);
}

[[nodiscard]] bool frame_pause(HANDLE object, DWORD milliseconds, DWORD result) noexcept {
  if (!t_draws || t_wake == nullptr || !t_wake->idle()) {
    return false;  // (asked first: is_timer is not free)
  }
  return (result == WAIT_TIMEOUT && milliseconds != 0 && milliseconds <= kFrameWaitMs) ||
         (result == WAIT_OBJECT_0 && is_timer(object));
}

// A visualizer's wait for any of `objects`, one of which is a waitable timer its copy set
// for a pause between frames (frame_timer_pause_ms; MilkDrop 2 waits for its timer, a stop
// and a wake, as long as it takes). While its thread draws for a stepped sink the timer is
// left out and the pause it stands for made instead: over, the timer has fired. Nullopt:
// no such timer, or not stepped - the caller waits as asked (the timer as it was set).
std::optional<DWORD> timer_paced(std::span<const HANDLE> objects, DWORD milliseconds, BOOL alertable,
                                 const void* caller) noexcept {
  if (!t_draws || !stepping() || objects.empty() || objects.size() > MAXIMUM_WAIT_OBJECTS) {
    return std::nullopt;
  }
  for (std::size_t at = 0; at < objects.size(); ++at) {
    const std::uint32_t pause_ms = frame_timer_pause_ms(objects[at]);
    if (pause_ms == 0 || pause_ms > milliseconds || !is_timer(objects[at])) {
      continue;
    }
    std::array<HANDLE, MAXIMUM_WAIT_OBJECTS> others{};
    const auto at_offset = static_cast<std::ptrdiff_t>(at);
    std::copy(objects.begin(), objects.begin() + at_offset, others.begin());
    std::copy(objects.begin() + at_offset + 1, objects.end(), others.begin() + at_offset);
    const std::optional<DWORD> result =
        paused(std::span<const HANDLE>(others).first(objects.size() - 1), pause_ms, alertable, caller);
    if (!result) {
      return std::nullopt;
    }
    const auto timer = static_cast<std::uint32_t>(at);
    const auto others_count = static_cast<DWORD>(objects.size() - 1);
    if (*result == WAIT_TIMEOUT) {
      return WAIT_OBJECT_0 + timer;
    }
    if (*result >= WAIT_OBJECT_0 && *result < WAIT_OBJECT_0 + others_count) {
      return WAIT_OBJECT_0 + video::step_rules::index_among_all(*result - WAIT_OBJECT_0, timer);
    }
    if (*result >= WAIT_ABANDONED_0 && *result < WAIT_ABANDONED_0 + others_count) {
      return WAIT_ABANDONED_0 + video::step_rules::index_among_all(*result - WAIT_ABANDONED_0, timer);
    }
    return *result;  // (WAIT_IO_COMPLETION, WAIT_FAILED)
  }
  return std::nullopt;
}

// Whether a wait's `result` is one of `objects` that is a frame's timer firing (for the hold while idle).
[[nodiscard]] bool frame_timer_fired(std::span<const HANDLE> objects, DWORD result) noexcept {
  if (!t_draws || t_wake == nullptr || !t_wake->idle() || result < WAIT_OBJECT_0 ||
      result - WAIT_OBJECT_0 >= objects.size()) {
    return false;  // (asked first: is_timer is not free)
  }
  return frame_timer_pause_ms(objects[result - WAIT_OBJECT_0]) != 0 &&
         is_timer(objects[result - WAIT_OBJECT_0]);
}

DWORD WINAPI wait_single(HANDLE object, DWORD milliseconds) {
  if (const std::optional<DWORD> paced =
          timer_paced(std::span(&object, 1), milliseconds, FALSE, _ReturnAddress())) {
    hold_while_idle(*paced == WAIT_OBJECT_0);
    return *paced;
  }
  const DWORD result = paused_wait(object, milliseconds, FALSE, _ReturnAddress());
  hold_while_idle(frame_pause(object, milliseconds, result));
  return result;
}

DWORD WINAPI wait_single_ex(HANDLE object, DWORD milliseconds, BOOL alertable) {
  if (const std::optional<DWORD> paced =
          timer_paced(std::span(&object, 1), milliseconds, alertable, _ReturnAddress())) {
    hold_while_idle(*paced == WAIT_OBJECT_0);
    return *paced;
  }
  const DWORD result = paused_wait(object, milliseconds, alertable, _ReturnAddress());
  hold_while_idle(frame_pause(object, milliseconds, result));
  return result;
}

DWORD wait_any(DWORD count, const HANDLE* objects, BOOL all, DWORD milliseconds, BOOL alertable,
               const void* caller) noexcept {
  if (objects == nullptr || count == 0 || count > MAXIMUM_WAIT_OBJECTS || all != FALSE) {
    return WaitForMultipleObjectsEx(count, objects, all, milliseconds, alertable);
  }
  const std::span<const HANDLE> those(objects, count);
  if (const std::optional<DWORD> paced = timer_paced(those, milliseconds, alertable, caller)) {
    hold_while_idle(frame_timer_fired(those, *paced));
    return *paced;
  }
  const DWORD result = WaitForMultipleObjectsEx(count, objects, all, milliseconds, alertable);
  hold_while_idle(frame_timer_fired(those, result));
  return result;
}

DWORD WINAPI wait_multiple(DWORD count, const HANDLE* objects, BOOL all, DWORD milliseconds) {
  return wait_any(count, objects, all, milliseconds, FALSE, _ReturnAddress());
}

DWORD WINAPI wait_multiple_ex(DWORD count, const HANDLE* objects, BOOL all, DWORD milliseconds,
                              BOOL alertable) {
  return wait_any(count, objects, all, milliseconds, alertable, _ReturnAddress());
}

void WINAPI sleep_for(DWORD milliseconds) {
  (void)paused_sleep(milliseconds, FALSE, _ReturnAddress());
  hold_while_idle(milliseconds != 0 && milliseconds <= kFrameWaitMs);
}

DWORD WINAPI sleep_for_ex(DWORD milliseconds, BOOL alertable) {
  const DWORD result = paused_sleep(milliseconds, alertable, _ReturnAddress());
  hold_while_idle(result == 0 && milliseconds != 0 && milliseconds <= kFrameWaitMs);
  return result;
}

// Which hosted window's sink `state` draws for: kept, so that what is kept for it can go
// when that window's visualizer does (forget_pictures_of).
void remember_sink(const Registry& registry, Chain& state, const Sink* sink) FOC_REQUIRES(registry.mutex) {
  if (sink != nullptr && state.drew_for == nullptr) {
    state.drew_for = window_of(registry, *sink);
  }
}

Watched watched(Registry& registry, const void* object) FOC_EXCLUDES(registry.mutex) {
  t_draws = true;
  // A little early is still on time: the wanted moments and the drawn ones drift.
  constexpr std::chrono::milliseconds kEarly{2};
  const MutexLock lock(registry.mutex);
  const auto found = registry.chains.find(object);
  if (found == registry.chains.end()) {
    return {};
  }
  ++registry.figures.presents;
  Chain& state = *found->second;
  // This thread draws for that sink: its pauses follow the sink's idling.
  if (const Sink* sink = state.window != nullptr
                             ? sink_of(registry, state.window)
                             : sink_of_size(registry, state.drawn_width, state.drawn_height);
      sink != nullptr && t_wake != sink->wake) {
    t_wake = sink->wake;
  }
  const Clock::time_point now = Clock::now();
  Sink* const sink = state.window != nullptr ? sink_of(registry, state.window)
                                             : sink_of_size(registry, state.drawn_width, state.drawn_height);
  remember_sink(registry, state, sink);
  // Frames on demand: the picture it was let go to draw for an ask is the one taken -
  // one for an ask not answered yet (asked for again meanwhile or not: whoever asks may
  // have gone on without it), and no other.
  if (sink != nullptr && sink->steps->on()) {
    if (t_steps != sink->steps) {
      t_steps = sink->steps;
    }
    const bool wanted = video::step_rules::taken(state.let_go_for, sink->steps->answered());
    if (wanted) {
      sink->steps->answer(state.let_go_for);
      state.last_taken = now;
    }
    return Watched{.state = &state, .due = wanted};
  }
  // Catching up, the clock runs faster than real time: pictures are taken that much
  // more often.
  const auto every = std::chrono::duration_cast<Clock::duration>(
      (sink != nullptr && sink->every > Clock::duration::zero() ? sink->every : registry.every) /
      g_picture_speed.load(std::memory_order_relaxed));
  if (state.released != Clock::time_point{}) {
    // How long it took from being let go to this present: it is let go that much
    // earlier next time (smoothed; within 1 ms and half a picture).
    constexpr int kKeep = 7;  // of 8 parts
    constexpr int kParts = 8;
    const Clock::duration took = now - state.released;
    state.lead = std::clamp<Clock::duration>(((state.lead * kKeep) + took) / kParts,
                                             std::chrono::milliseconds(1), every / 2);
    state.released = {};
  }
  bool due = false;
  if (sink != nullptr && sink->next_due != Clock::time_point{}) {
    // From half a picture before: a visualizer let go early still waits for its own
    // timer, and presents anywhere in its own frame time - the present nearest the due
    // time is the one taken (the next due time is a whole picture on).
    due = now >= sink->next_due - std::max<Clock::duration>(kEarly, every / 2);
    if (due) {
      state.last_taken = now;
      sink->next_due += every;
      if (sink->next_due <= now) {
        sink->next_due = now + every;  // fell behind: the next one a picture from now
      }
    }
  } else {
    due = now - state.last_taken >= every - kEarly;
    if (due) {
      state.last_taken = now;
    }
  }
  return Watched{.state = &state, .due = due};
}

// Waits `span` on a precise timer (one per thread).
void wait_precisely(Clock::duration span) {
  HANDLE timer = precise_timer();  // NOLINT(misc-const-correctness): a handle, not a pointer to const
  constexpr long long kNanosecondsPerTick = 100;
  LARGE_INTEGER due{};
  due.QuadPart = -std::chrono::duration_cast<std::chrono::nanoseconds>(span).count() / kNanosecondsPerTick;
  if (timer != nullptr && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) != 0) {
    WaitForSingleObject(timer, INFINITE);
  }
}

// Frames on demand: a visualizer that has finished a picture is held here until the next
// one is asked for, so that it draws exactly one for each - but never for long: its
// thread may have other work (a copy's own thread runs the copy's messages).
void hold_for_step(const Steps& steps, std::uint64_t& let_go_for) noexcept {
  constexpr std::chrono::milliseconds kHoldAtMost{250};
  const Clock::time_point until = Clock::now() + kHoldAtMost;
  while (steps.on()) {
    const std::uint64_t asked = steps.asked();
    if (video::step_rules::let_go(asked, steps.answered(), let_go_for)) {
      let_go_for = asked;  // a picture is wanted that this has not drawn for yet
      return;
    }
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(until - Clock::now()).count();
    if (left <= 0) {
      return;  // nothing asked for: on with its own business, unhurried
    }
    WaitForSingleObject(steps.event(), static_cast<DWORD>(left));
  }
}

// After a visualizer finished a picture: if it came back sooner than half a picture's
// time after the one before (its wait for the screen returned at once: display off,
// screen locked, not composed), it waits out the rest on a precise timer, so that it
// never spins.
void pace(Chain& state) {
  // Idle: frozen, but for one draw every few seconds (a safety: it stays alive); let go at
  // once when idling ends (measured: the first new picture 0-5 ms after the sound).
  constexpr std::chrono::milliseconds kIdleDrawEvery{5000};
  Registry& registry = Registry::instance();
  Clock::duration shortest{};
  std::shared_ptr<Wake> wake;
  std::shared_ptr<Steps> steps;  // frames on demand: held until one is asked for
  Clock::time_point let_go;      // with due times: when it is to draw the next picture
  {
    const MutexLock lock(registry.mutex);
    const Sink* sink = state.window != nullptr
                           ? sink_of(registry, state.window)
                           : sink_of_size(registry, state.drawn_width, state.drawn_height);
    const Clock::duration every =
        sink != nullptr && sink->every > Clock::duration::zero() ? sink->every : registry.every;
    shortest = std::chrono::duration_cast<Clock::duration>(
        every / (kDrawsPerPicture * g_picture_speed.load(std::memory_order_relaxed)));
    if (sink != nullptr && sink->idle) {
      shortest = kIdleDrawEvery;
      wake = sink->wake;
    } else if (sink != nullptr && sink->steps->on()) {
      steps = sink->steps;
    } else if (sink != nullptr && sink->next_due != Clock::time_point{} &&
               g_picture_speed.load(std::memory_order_relaxed) <= 1.0) {
      let_go = sink->next_due - state.lead - std::chrono::milliseconds(1);
    }
  }
  if (steps != nullptr) {
    hold_for_step(*steps, state.let_go_for);
    state.last_drawn = Clock::now();
    return;
  }
  if (let_go != Clock::time_point{}) {
    // Drawn for the next due time, not before: one picture per picture wanted.
    const Clock::time_point now = Clock::now();
    if (now < let_go) {
      wait_precisely(let_go - now);
      const MutexLock lock(registry.mutex);
      ++registry.figures.paced;
    }
    state.released = Clock::now();
    state.last_drawn = state.released;
    return;
  }
  if (wake != nullptr) {
    const Clock::time_point allowed = state.last_drawn + shortest;
    const Clock::time_point now = Clock::now();
    if (now < allowed) {
      // Held, unless the idling ends meanwhile.
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(allowed - now).count() + 1;
      WaitForSingleObject(wake->get(), static_cast<DWORD>(left));
    }
    state.last_drawn = Clock::now();
    return;
  }
  const Clock::time_point now = Clock::now();
  const Clock::time_point allowed = state.last_drawn + shortest;
  if (now < allowed) {
    wait_precisely(allowed - now);
    const MutexLock lock(registry.mutex);
    ++registry.figures.paced;
  }
  state.last_drawn = Clock::now();
}

// Before a watched swap chain shows a picture: take it (unless the call only tests
// whether presenting would work). Returns the original Present to call.
Chain* before_present(IDXGISwapChain* chain, UINT flags) {
  Registry& registry = Registry::instance();
  const Watched found = watched(registry, chain);
  if (found.state == nullptr) {
    return nullptr;
  }
  ComPtr<ID3D11Texture2D> back;
  if (found.due && (flags & kPresentTestOnly) == 0 &&
      chain->GetBuffer(0, IID_ID3D11Texture2D, reinterpret_cast<void**>(back.GetAddressOf())) >= 0 &&
      back != nullptr) {
    capture(registry, back, *found.state);
  }
  return found.state;
}

// "Occluded" means "nobody can see this window": true for a cloaked one, and a
// reason for a visualiser to stop drawing. Hosted windows' visualisers are not told.
HRESULT after_present(HRESULT result, Chain& state) {
  Registry& registry = Registry::instance();
  pace(state);
  if (result == DXGI_STATUS_OCCLUDED) {
    const MutexLock lock(registry.mutex);
    ++registry.figures.occlusion_hidden;
    return S_OK;
  }
  if (result >= 0) {
    return result;
  }
  const bool lost = result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET ||
                    result == DXGI_ERROR_DEVICE_HUNG;
  PictureSink* sink = nullptr;
  const MutexLock taking(registry.taking);
  {
    const MutexLock lock(registry.mutex);
    ++registry.figures.present_failures;
    registry.figures.last_failure = static_cast<std::uint32_t>(result);
    if (lost) {
      ++registry.figures.device_losses;
      sink = sink_for(registry, state.window, state.width, state.height, false);
    }
  }
  if (sink != nullptr) {
    sink->lost();
  }
  return result;
}

using PresentFunction = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Function = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT,
                                                     const DXGI_PRESENT_PARAMETERS*);

HRESULT STDMETHODCALLTYPE present(IDXGISwapChain* chain, UINT interval, UINT flags) {
  Chain* state = before_present(chain, flags);
  if (state == nullptr) {
    // (Not in our records any more: presented as if never watched.)
    return reinterpret_cast<PresentFunction>(original_table(chain)[kPresent])(chain, interval, flags);
  }
  return after_present(reinterpret_cast<PresentFunction>(state->original[kPresent])(chain, interval, flags),
                       *state);
}

HRESULT STDMETHODCALLTYPE present1(IDXGISwapChain1* chain, UINT interval, UINT flags,
                                   const DXGI_PRESENT_PARAMETERS* parameters) {
  Chain* state = before_present(chain, flags);
  if (state == nullptr) {
    return reinterpret_cast<Present1Function>(original_table(chain)[kPresent1])(chain, interval, flags,
                                                                                parameters);
  }
  return after_present(
      reinterpret_cast<Present1Function>(state->original[kPresent1])(chain, interval, flags, parameters),
      *state);
}

struct Replacement {
  std::size_t entry = 0;
  void* function = nullptr;
};

// Something a copy draws to (a swap chain, a Direct2D window target): watched from now
// on, through the functions given.
void watch(void* object, HWND window, std::span<const Replacement> replacements) {
  Registry& registry = Registry::instance();
  std::unique_ptr<Chain> old;  // (let go of after the lock)
  const MutexLock lock(registry.mutex);
  const auto found = registry.chains.find(object);
  if (found != registry.chains.end()) {
    if (*static_cast<void***>(object) == found->second->table) {
      return;  // watched already
    }
    // A new one where an old one used to be (one whose end we did not see): the old
    // one's state goes.
    old = std::move(found->second);
    registry.chains.erase(found);
  }
  auto state = std::make_unique<Chain>();
  state->window = window;
  state->original = private_table(registry, object);
  void** table = *static_cast<void***>(object);
  state->table = table;
  for (const Replacement& replacement : replacements) {
    table[replacement.entry] = replacement.function;
  }
  table[kRelease] = reinterpret_cast<void*>(&release_watched);
  registry.chains.emplace(object, std::move(state));
  ++registry.figures.swap_chains;
}

void watch_chain(IDXGISwapChain1* chain, HWND window) {
  const std::array<Replacement, 2> replacements{
      Replacement{.entry = kPresent, .function = reinterpret_cast<void*>(&present)},
      Replacement{.entry = kPresent1, .function = reinterpret_cast<void*>(&present1)}};
  watch(chain, window, replacements);
}

// ---- Direct2D window targets (the built-in visualizations draw through them)

// Why a Direct2D target's picture could not be read (kept in last_failure):
enum class Unreadable : std::uint8_t { NoContext = 1, NoBitmap = 2, NoCopy = 3, NoMap = 4, NoSink = 5 };

void give_up(Registry& registry, Unreadable why) FOC_EXCLUDES(registry.mutex) {
  const MutexLock lock(registry.mutex);
  ++registry.figures.unreadable;
  registry.figures.last_failure = static_cast<std::uint32_t>(why);
}

// Copies what a Direct2D target has drawn into the next readable bitmap (on the
// graphics card), and hands the one copied two pictures ago to the window's sink.
void capture_target(Registry& registry, ID2D1RenderTarget* target, Chain& state)
    FOC_EXCLUDES(registry.mutex) {
  constexpr float kPlainDpi = 96.0F;
  const Clock::time_point started = Clock::now();
  const D2D1_SIZE_U size = target->GetPixelSize();
  const D2D1_PIXEL_FORMAT format = target->GetPixelFormat();
  // A target drawing into a device context has no window of its own: matched by size.
  state.drawn_width = size.width;
  state.drawn_height = size.height;
  if (!has_sink(registry, state.window, size.width, size.height)) {
    give_up(registry, Unreadable::NoSink);
    return;
  }
  const ComPtr<ID2D1RenderTarget> held(target);
  ComPtr<ID2D1DeviceContext> context;
  if (held.As(&context) < 0) {
    give_up(registry, Unreadable::NoContext);
    return;
  }
  if (state.readable.at(0) == nullptr || state.width != size.width || state.height != size.height ||
      state.format != format.format) {
    const D2D1_BITMAP_PROPERTIES1 properties{
        .pixelFormat = format,
        .dpiX = kPlainDpi,
        .dpiY = kPlainDpi,
        .bitmapOptions = D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        .colorContext = nullptr};
    for (std::size_t slot = 0; slot < kStagingSlots; ++slot) {
      state.readable.at(slot).Reset();
      state.pending.at(slot) = false;
      if (context->CreateBitmap(size, nullptr, 0, &properties, state.readable.at(slot).GetAddressOf()) < 0) {
        state.readable.at(0).Reset();
        give_up(registry, Unreadable::NoBitmap);
        return;
      }
    }
    state.width = size.width;
    state.height = size.height;
    state.format = format.format;
  }
  if (state.readable.at(state.next)->CopyFromRenderTarget(nullptr, target, nullptr) < 0) {
    give_up(registry, Unreadable::NoCopy);
    return;
  }
  state.pending.at(state.next) = true;
  state.finished.at(state.next) = started;
  // Read two presents on, when the card has long finished the copy - but frames on
  // demand are read at once (the read waits for the card): the picture asked for is
  // this one, and no other present follows until it has been handed over.
  const std::size_t copied = state.next;
  state.next = (state.next + 1) % kStagingSlots;
  const std::size_t oldest = stepping() ? copied : state.next;
  if (!state.pending.at(oldest)) {
    return;
  }
  D2D1_MAPPED_RECT mapped{};
  if (state.readable.at(oldest)->Map(D2D1_MAP_OPTIONS_READ, &mapped) < 0) {
    give_up(registry, Unreadable::NoMap);
    return;
  }
  note_route(PictureRoute::Direct2dReadback);
  hand_over(registry, Finished{.window = state.window,
                               .pixels = reinterpret_cast<const std::byte*>(mapped.bits),
                               .pitch = mapped.pitch,
                               .width = state.width,
                               .height = state.height,
                               .red_first = format.format == DXGI_FORMAT_R8G8B8A8_UNORM,
                               .drawn = true,
                               .finished = state.finished.at(oldest),
                               .started = started});
  state.readable.at(oldest)->Unmap();
  state.pending.at(oldest) = false;
}

using DrawEndFunction = HRESULT(STDMETHODCALLTYPE*)(ID2D1RenderTarget*, D2D1_TAG*, D2D1_TAG*);

// A watched Direct2D target finishes a picture: what it drew is carried out first,
// then taken. Returns the original EndDraw to call.
Chain* before_end_draw(ID2D1RenderTarget* target) {
  Registry& registry = Registry::instance();
  const Watched found = watched(registry, target);
  if (found.state == nullptr) {
    return nullptr;
  }
  if (found.due &&
      reinterpret_cast<DrawEndFunction>(found.state->original[kFlush])(target, nullptr, nullptr) >= 0) {
    // Drawn into our own texture on the encoder's card: handed over there; otherwise (or
    // if that does not work) read back.
    bool shared = false;
    if (found.state->own_texture != nullptr) {
      D3D11_TEXTURE2D_DESC description{};
      found.state->own_texture->GetDesc(&description);
      shared = share(registry, *found.state->own_texture.Get(), description, *found.state, Clock::now());
      note_route(shared ? PictureRoute::Direct2dProxy : PictureRoute::Direct2dReadback);
    }
    if (!shared) {
      capture_target(registry, target, *found.state);
    }
  }
  return found.state;
}

HRESULT STDMETHODCALLTYPE end_draw(ID2D1RenderTarget* target, D2D1_TAG* first, D2D1_TAG* second) {
  Chain* state = before_end_draw(target);
  if (state == nullptr) {
    return reinterpret_cast<DrawEndFunction>(original_table(target)[kEndDraw])(target, first, second);
  }
  return after_present(reinterpret_cast<DrawEndFunction>(state->original[kEndDraw])(target, first, second),
                       *state);
}

using QueryFunction = HRESULT(STDMETHODCALLTYPE*)(IUnknown*, REFIID, void**);

// The common interfaces a Direct2D target is asked for, by name.
std::string interface_name(REFIID asked) {
  struct Named {
    GUID id;
    const char* name;
  };
  // From the SDK's headers (DX_DECLARE_INTERFACE).
  static constexpr std::array<Named, 9> kKnown{
      Named{.id = GUID{.Data1 = 0x00000000,
                       .Data2 = 0x0000,
                       .Data3 = 0x0000,
                       .Data4 = {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}},
            .name = "IUnknown"},
      Named{.id = GUID{.Data1 = 0x2cd90691,
                       .Data2 = 0x12e2,
                       .Data3 = 0x11dc,
                       .Data4 = {0x9f, 0xed, 0x00, 0x11, 0x43, 0xa0, 0x55, 0xf9}},
            .name = "ID2D1Resource"},
      Named{.id = GUID{.Data1 = 0x2cd90694,
                       .Data2 = 0x12e2,
                       .Data3 = 0x11dc,
                       .Data4 = {0x9f, 0xed, 0x00, 0x11, 0x43, 0xa0, 0x55, 0xf9}},
            .name = "ID2D1RenderTarget"},
      Named{.id = GUID{.Data1 = 0x2cd90698,
                       .Data2 = 0x12e2,
                       .Data3 = 0x11dc,
                       .Data4 = {0x9f, 0xed, 0x00, 0x11, 0x43, 0xa0, 0x55, 0xf9}},
            .name = "ID2D1HwndRenderTarget"},
      Named{.id = GUID{.Data1 = 0x1c51bc64,
                       .Data2 = 0xde61,
                       .Data3 = 0x46fd,
                       .Data4 = {0x98, 0x99, 0x63, 0xa5, 0xd8, 0xf0, 0x39, 0x50}},
            .name = "ID2D1DCRenderTarget"},
      Named{.id = GUID{.Data1 = 0xe0db51c3,
                       .Data2 = 0x6f77,
                       .Data3 = 0x4bae,
                       .Data4 = {0xb3, 0xd5, 0xe4, 0x75, 0x09, 0xb3, 0x58, 0x38}},
            .name = "ID2D1GdiInteropRenderTarget"},
      Named{.id = GUID{.Data1 = 0xe8f7fe7a,
                       .Data2 = 0x191c,
                       .Data3 = 0x466d,
                       .Data4 = {0xad, 0x95, 0x97, 0x56, 0x78, 0xbd, 0xa9, 0x98}},
            .name = "ID2D1DeviceContext"},
      Named{.id = GUID{.Data1 = 0xd37f57e4,
                       .Data2 = 0x6908,
                       .Data3 = 0x459f,
                       .Data4 = {0xa1, 0x99, 0xe7, 0x2f, 0x24, 0xf7, 0x99, 0x87}},
            .name = "ID2D1DeviceContext1"},
      Named{.id = GUID{.Data1 = 0x394ea6a3,
                       .Data2 = 0x0c34,
                       .Data3 = 0x4321,
                       .Data4 = {0x95, 0x0b, 0x6c, 0xa2, 0x0f, 0x0b, 0xe6, 0xc7}},
            .name = "ID2D1DeviceContext2"}};
  for (const Named& known : kKnown) {
    if (IsEqualGUID(known.id, asked) != 0) {
      return known.name;
    }
  }
  std::array<wchar_t, 64> text{};
  const int length = StringFromGUID2(asked, text.data(), static_cast<int>(text.size()));
  std::string out;
  for (int index = 0; index + 1 < length; ++index) {
    out += static_cast<char>(text.at(static_cast<std::size_t>(index)));
  }
  return out;
}

// What a watched Direct2D target is asked for, each kind told once (an event): whether
// a visualizer needs more than the plain render target decides how its picture can be
// drawn for us.
HRESULT STDMETHODCALLTYPE target_query(IUnknown* target, REFIID asked, void** out) {
  Registry& registry = Registry::instance();
  void* const* original = nullptr;
  {
    const MutexLock lock(registry.mutex);
    const auto found = registry.chains.find(target);
    original = found == registry.chains.end() ? nullptr : found->second->original;
  }
  if (original == nullptr) {
    if (out != nullptr) {
      *out = nullptr;
    }
    return E_NOINTERFACE;
  }
  const HRESULT result = reinterpret_cast<QueryFunction>(original[0])(target, asked, out);
  static Mutex told_mutex;
  static std::vector<GUID> told;
  bool tell = false;
  {
    const MutexLock lock(told_mutex);
    if (std::ranges::none_of(told, [&asked](const GUID& id) { return IsEqualGUID(id, asked) != 0; })) {
      told.push_back(asked);
      tell = true;
    }
  }
  if (tell) {
    VideoBoard::instance().add_event("Direct2D target asked for " + interface_name(asked) +
                                     (result >= 0 ? ": given" : ": not given"));
  }
  return result;
}

// Never "occluded": that is a reason to stop drawing, and nobody sees these windows
// but the TV.
D2D1_WINDOW_STATE STDMETHODCALLTYPE check_window_state(ID2D1HwndRenderTarget* /*target*/) {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  ++registry.figures.visible_questions;
  return D2D1_WINDOW_STATE_NONE;
}

void* const* factory_original(const void* factory) {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  const auto found = registry.factories.find(factory);
  return found == registry.factories.end() ? nullptr : found->second.original;
}

using ForHwndFunction = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND,
                                                    const DXGI_SWAP_CHAIN_DESC1*,
                                                    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*,
                                                    IDXGISwapChain1**);
using ForCompositionFunction = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*,
                                                           const DXGI_SWAP_CHAIN_DESC1*, IDXGIOutput*,
                                                           IDXGISwapChain1**);

HRESULT STDMETHODCALLTYPE for_hwnd(IDXGIFactory2* factory, IUnknown* device, HWND window,
                                   const DXGI_SWAP_CHAIN_DESC1* description,
                                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIOutput* output,
                                   IDXGISwapChain1** chain) {
  void* const* original = factory_original(factory);
  if (original == nullptr) {
    return E_UNEXPECTED;
  }
  const HRESULT result = reinterpret_cast<ForHwndFunction>(original[kCreateSwapChainForHwnd])(
      factory, device, window, description, fullscreen, output, chain);
  if (result >= 0 && chain != nullptr && *chain != nullptr) {
    watch_chain(*chain, window);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE for_composition(IDXGIFactory2* factory, IUnknown* device,
                                          const DXGI_SWAP_CHAIN_DESC1* description, IDXGIOutput* output,
                                          IDXGISwapChain1** chain) {
  void* const* original = factory_original(factory);
  if (original == nullptr) {
    return E_UNEXPECTED;
  }
  const HRESULT result = reinterpret_cast<ForCompositionFunction>(original[kCreateSwapChainForComposition])(
      factory, device, description, output, chain);
  if (result >= 0 && chain != nullptr && *chain != nullptr) {
    watch_chain(*chain, nullptr);
  }
  return result;
}

using HwndTargetFunction = HRESULT(STDMETHODCALLTYPE*)(ID2D1Factory*, const D2D1_RENDER_TARGET_PROPERTIES*,
                                                       const D2D1_HWND_RENDER_TARGET_PROPERTIES*,
                                                       ID2D1HwndRenderTarget**);

// A graphics device on `card` that Direct2D can draw with (one per card, kept).
ComPtr<ID3D11Device> device_on_card(Registry& registry, std::uint64_t card) FOC_EXCLUDES(registry.mutex) {
  {
    const MutexLock lock(registry.mutex);
    if (const auto found = registry.devices.find(card); found != registry.devices.end()) {
      return found->second;
    }
  }
  const auto making = std::chrono::steady_clock::now();
  ComPtr<IDXGIFactory1> factory;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an untyped out pointer
  if (CreateDXGIFactory1(IID_IDXGIFactory1, reinterpret_cast<void**>(factory.GetAddressOf())) < 0) {
    return nullptr;
  }
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT index = 0; factory->EnumAdapters1(index, adapter.ReleaseAndGetAddressOf()) >= 0; ++index) {
    DXGI_ADAPTER_DESC1 description{};
    if (adapter->GetDesc1(&description) < 0 || video::card_id(description.AdapterLuid) != card) {
      continue;
    }
    ComPtr<ID3D11Device> device;
    constexpr std::array<D3D_FEATURE_LEVEL, 3> kLevels{D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                                       D3D_FEATURE_LEVEL_10_1};
    if (D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                          kLevels.data(), static_cast<UINT>(kLevels.size()), D3D11_SDK_VERSION, &device,
                          nullptr, nullptr) < 0) {
      return nullptr;
    }
    // Two copies (the preview's and the cast's) may capture with it on their own threads.
    if (ComPtr<ID3D11Multithread> guarded; device.As(&guarded) >= 0) {
      guarded->SetMultithreadProtected(TRUE);
    }
    {
      const MutexLock lock(registry.mutex);
      registry.devices.emplace(card, device);
    }
    // What it costs to make again (the wait to let it go follows from that and what it holds).
    holdings::set(holdings::Part::CardDevice, holdings::State::InUse,
                  std::format("made in {} ms", std::chrono::duration_cast<std::chrono::milliseconds>(
                                                   std::chrono::steady_clock::now() - making)
                                                   .count()));
    return device;
  }
  return nullptr;
}

// For a window target the visualizer asks for: when its window's sink takes pictures on
// a graphics card, a proxy drawing into a texture there (see d2d_target_proxy.h); null
// (the window target as asked) otherwise, or if anything on the way fails.
ID2D1HwndRenderTarget* proxy_target(ID2D1Factory& factory, const D2D1_RENDER_TARGET_PROPERTIES& properties,
                                    const D2D1_HWND_RENDER_TARGET_PROPERTIES& window_properties) {
  Registry& registry = Registry::instance();
  D2D1_SIZE_U size = window_properties.pixelSize;
  if (size.width == 0 || size.height == 0) {
    RECT client{};
    GetClientRect(window_properties.hwnd, &client);
    size = D2D1::SizeU(static_cast<UINT32>(client.right), static_cast<UINT32>(client.bottom));
  }
  if (size.width == 0 || size.height == 0) {
    return nullptr;
  }
  const std::optional<std::uint64_t> card =
      card_wanted(registry, window_properties.hwnd, size.width, size.height);
  if (!card) {
    return nullptr;  // its pictures are taken in memory: the window target as asked
  }
  const ComPtr<ID3D11Device> device = device_on_card(registry, *card);
  if (device == nullptr) {
    return nullptr;
  }
  const bool gdi =
      (static_cast<UINT>(properties.usage) & static_cast<UINT>(D2D1_RENDER_TARGET_USAGE_GDI_COMPATIBLE)) != 0;
  D3D11_TEXTURE2D_DESC description{};
  description.Width = size.width;
  description.Height = size.height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags =
      static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE);
  description.MiscFlags = gdi ? static_cast<UINT>(D3D11_RESOURCE_MISC_GDI_COMPATIBLE) : 0U;
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<IDXGISurface> surface;
  if (device->CreateTexture2D(&description, nullptr, &texture) < 0 || texture.As(&surface) < 0) {
    return nullptr;
  }
  // As asked, but on the texture: its format where none was said, and drawn by the card.
  D2D1_RENDER_TARGET_PROPERTIES wanted = properties;
  if (wanted.pixelFormat.format == DXGI_FORMAT_UNKNOWN) {
    wanted.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
  }
  if (wanted.pixelFormat.alphaMode == D2D1_ALPHA_MODE_UNKNOWN) {
    wanted.pixelFormat.alphaMode = D2D1_ALPHA_MODE_IGNORE;
  }
  wanted.type = D2D1_RENDER_TARGET_TYPE_DEFAULT;
  ComPtr<ID2D1RenderTarget> real;
  if (factory.CreateDxgiSurfaceRenderTarget(surface.Get(), &wanted, &real) < 0) {
    return nullptr;
  }
  const std::array<Replacement, 2> replacements{
      Replacement{.entry = 0, .function = reinterpret_cast<void*>(&target_query)},
      Replacement{.entry = kEndDraw, .function = reinterpret_cast<void*>(&end_draw)}};
  watch(real.Get(), window_properties.hwnd, replacements);
  {
    const MutexLock lock(registry.mutex);
    if (const auto found = registry.chains.find(real.Get()); found != registry.chains.end()) {
      found->second->own_texture = std::move(texture);
    }
    ++registry.figures.drawn_on_card;
  }
  VideoBoard::instance().add_event("Picture: a Direct2D visualizer draws on the encoder's graphics card");
  return make_window_target_proxy(std::move(real), window_properties.hwnd, size);
}

}  // namespace

void note_proxy_resized(D2D1_SIZE_U from, D2D1_SIZE_U to) {
  VideoBoard::instance().add_event(
      std::format("Direct2D target: asked to resize from {}x{} to {}x{}: told to make "
                  "its target again",
                  from.width, from.height, to.width, to.height));
}

namespace {

HRESULT STDMETHODCALLTYPE create_hwnd_target(ID2D1Factory* factory,
                                             const D2D1_RENDER_TARGET_PROPERTIES* properties,
                                             const D2D1_HWND_RENDER_TARGET_PROPERTIES* window_properties,
                                             ID2D1HwndRenderTarget** target) {
  void* const* original = factory_original(factory);
  if (original == nullptr) {
    return E_UNEXPECTED;
  }
  if (factory != nullptr && properties != nullptr && window_properties != nullptr && target != nullptr) {
    if (ID2D1HwndRenderTarget* proxy = proxy_target(*factory, *properties, *window_properties);
        proxy != nullptr) {
      *target = proxy;
      return S_OK;
    }
  }
  const HRESULT result = reinterpret_cast<HwndTargetFunction>(original[kCreateHwndRenderTarget])(
      factory, properties, window_properties, target);
  if (result >= 0 && target != nullptr && *target != nullptr && window_properties != nullptr) {
    const std::array<Replacement, 3> replacements{
        Replacement{.entry = 0, .function = reinterpret_cast<void*>(&target_query)},
        Replacement{.entry = kEndDraw, .function = reinterpret_cast<void*>(&end_draw)},
        Replacement{.entry = kCheckWindowState, .function = reinterpret_cast<void*>(&check_window_state)}};
    watch(*target, window_properties->hwnd, replacements);
  }
  return result;
}

using DcTargetFunction = HRESULT(STDMETHODCALLTYPE*)(ID2D1Factory*, const D2D1_RENDER_TARGET_PROPERTIES*,
                                                     ID2D1DCRenderTarget**);

// A target that draws into a device context (a bitmap the visualizer then copies to
// its window): watched like a window target, matched to a hosted window by size.
HRESULT STDMETHODCALLTYPE create_dc_target(ID2D1Factory* factory,
                                           const D2D1_RENDER_TARGET_PROPERTIES* properties,
                                           ID2D1DCRenderTarget** target) {
  void* const* original = factory_original(factory);
  if (original == nullptr) {
    return E_UNEXPECTED;
  }
  const HRESULT result =
      reinterpret_cast<DcTargetFunction>(original[kCreateDCRenderTarget])(factory, properties, target);
  if (result >= 0 && target != nullptr && *target != nullptr) {
    const std::array<Replacement, 2> replacements{
        Replacement{.entry = 0, .function = reinterpret_cast<void*>(&target_query)},
        Replacement{.entry = kEndDraw, .function = reinterpret_cast<void*>(&end_draw)}};
    watch(*target, nullptr, replacements);
  }
  return result;
}

// A factory (of either kind) gets a private table with the given replacements, unless
// it has one already.
void watch_factory(void* factory, std::span<const Replacement> replacements) {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  // A factory at an address seen before may be a new one (the old one was let go):
  // it is ours only if it still has the private table.
  const auto found = registry.factories.find(factory);
  if (found != registry.factories.end() && *static_cast<void***>(factory) == found->second.table) {
    return;
  }
  void** original = private_table(registry, factory);
  void** table = *static_cast<void***>(factory);
  for (const Replacement& replacement : replacements) {
    table[replacement.entry] = replacement.function;
  }
  registry.factories.insert_or_assign(factory, Registry::Factory{.original = original, .table = table});
}

// The copy's D2D1CreateFactory: the real one, and the factory gets a private table.
HRESULT WINAPI create_d2d_factory(D2D1_FACTORY_TYPE type, REFIID interface_id,
                                  const D2D1_FACTORY_OPTIONS* options, void** factory) {
  const HRESULT result = D2D1CreateFactory(type, interface_id, options, factory);
  if (result < 0 || factory == nullptr || *factory == nullptr) {
    return result;
  }
  const std::array<Replacement, 2> replacements{
      Replacement{.entry = kCreateHwndRenderTarget, .function = reinterpret_cast<void*>(&create_hwnd_target)},
      Replacement{.entry = kCreateDCRenderTarget, .function = reinterpret_cast<void*>(&create_dc_target)}};
  watch_factory(*factory, replacements);
  return result;
}

HRESULT watch_dxgi_factory(HRESULT result, void* const* factory);
HRESULT STDMETHODCALLTYPE register_occlusion_window(IDXGIFactory2* factory, HWND window, UINT message,
                                                    DWORD* cookie);
HRESULT STDMETHODCALLTYPE register_occlusion_event(IDXGIFactory2* factory, HANDLE event, DWORD* cookie);
void STDMETHODCALLTYPE unregister_occlusion(IDXGIFactory2* factory, DWORD cookie);

// The copy's CreateDXGIFactory2 (and the older two): the real one, and the factory
// gets a private table.
HRESULT WINAPI create_factory2(UINT flags, REFIID interface_id, void** factory) {
  return watch_dxgi_factory(CreateDXGIFactory2(flags, interface_id, factory), factory);
}
HRESULT WINAPI create_factory1(REFIID interface_id, void** factory) {
  return watch_dxgi_factory(CreateDXGIFactory1(interface_id, factory), factory);
}
HRESULT WINAPI create_factory(REFIID interface_id, void** factory) {
  return watch_dxgi_factory(CreateDXGIFactory(interface_id, factory), factory);
}

HRESULT watch_dxgi_factory(HRESULT result, void* const* factory) {
  if (result < 0 || factory == nullptr || *factory == nullptr) {
    return result;
  }
  ComPtr<IDXGIFactory2> second;
  if (static_cast<IUnknown*>(*factory)->QueryInterface(IID_IDXGIFactory2,
                                                       reinterpret_cast<void**>(second.GetAddressOf())) < 0) {
    return result;  // too old a factory to make these swap chains
  }
  const std::array<Replacement, 5> replacements{
      Replacement{.entry = kCreateSwapChainForHwnd, .function = reinterpret_cast<void*>(&for_hwnd)},
      Replacement{.entry = kCreateSwapChainForComposition,
                  .function = reinterpret_cast<void*>(&for_composition)},
      Replacement{.entry = kRegisterOcclusionStatusWindow,
                  .function = reinterpret_cast<void*>(&register_occlusion_window)},
      Replacement{.entry = kRegisterOcclusionStatusEvent,
                  .function = reinterpret_cast<void*>(&register_occlusion_event)},
      Replacement{.entry = kUnregisterOcclusionStatus,
                  .function = reinterpret_cast<void*>(&unregister_occlusion)}};
  watch_factory(second.Get(), replacements);
  return result;
}

// The factory behind a device the copy made: a visualizer that makes its device with
// D3D11CreateDevice reaches the factory for its swap chains through the device's adapter
// (IDXGIAdapter::GetParent), never through CreateDXGIFactory - the Oscilloscope (Direct2D)
// does; unwatched, its presents were never seen and its window was read instead (PrintWindow:
// ~10 pictures a second at 2160p and 4,300 page faults each, measured 2026-12-06).
void watch_device_factory(ID3D11Device* device) {
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> adapter;
  void* factory = nullptr;
  if (device == nullptr ||
      device->QueryInterface(IID_IDXGIDevice, reinterpret_cast<void**>(dxgi.GetAddressOf())) < 0 ||
      dxgi->GetAdapter(adapter.GetAddressOf()) < 0 || adapter->GetParent(IID_IDXGIFactory2, &factory) < 0 ||
      factory == nullptr) {
    return;
  }
  (void)watch_dxgi_factory(S_OK, &factory);
  static_cast<IUnknown*>(factory)->Release();
}

// The copy's D3D11CreateDevice: the real one, and the factory behind the device is watched.
HRESULT WINAPI create_device(IDXGIAdapter* adapter, D3D_DRIVER_TYPE type, HMODULE software, UINT flags,
                             const D3D_FEATURE_LEVEL* levels, UINT level_count, UINT sdk_version,
                             ID3D11Device** device, D3D_FEATURE_LEVEL* level, ID3D11DeviceContext** context) {
  const HRESULT result = D3D11CreateDevice(adapter, type, software, flags, levels, level_count, sdk_version,
                                           device, level, context);
  if (result >= 0 && device != nullptr) {
    watch_device_factory(*device);
  }
  return result;
}

// The copy's D3D11CreateDeviceAndSwapChain: the same, and the swap chain made with the
// device is watched as one its factory made.
HRESULT WINAPI create_device_and_chain(IDXGIAdapter* adapter, D3D_DRIVER_TYPE type, HMODULE software,
                                       UINT flags, const D3D_FEATURE_LEVEL* levels, UINT level_count,
                                       UINT sdk_version, const DXGI_SWAP_CHAIN_DESC* description,
                                       IDXGISwapChain** chain, ID3D11Device** device,
                                       D3D_FEATURE_LEVEL* level, ID3D11DeviceContext** context) {
  const HRESULT result =
      D3D11CreateDeviceAndSwapChain(adapter, type, software, flags, levels, level_count, sdk_version,
                                    description, chain, device, level, context);
  if (result < 0) {
    return result;
  }
  if (device != nullptr) {
    watch_device_factory(*device);
  }
  ComPtr<IDXGISwapChain1> first;
  if (chain != nullptr && *chain != nullptr && description != nullptr &&
      (*chain)->QueryInterface(IID_IDXGISwapChain1, reinterpret_cast<void**>(first.GetAddressOf())) >= 0) {
    watch_chain(first.Get(), description->OutputWindow);
  }
  return result;
}

// Whether the copy is asking about a window it is to believe is on show: its hosted
// window (or a window inside it), or foobar2000's main window.
bool shown(Registry& registry, HWND window) FOC_REQUIRES(registry.mutex) {
  if (window == nullptr) {
    return false;
  }
  auto* const root = GetAncestor(window, GA_ROOT);
  return sink_of(registry, window) != nullptr ||
         std::ranges::find(registry.main_windows, window) != registry.main_windows.end() ||
         std::ranges::find(registry.main_windows, root) != registry.main_windows.end();
}

// The copy's DwmGetWindowAttribute: such a window is "not cloaked".
HRESULT WINAPI window_attribute(HWND window, DWORD attribute, PVOID value, DWORD size) {
  const HRESULT result = DwmGetWindowAttribute(window, attribute, value, size);
  if (attribute != DWMWA_CLOAKED || value == nullptr || size < sizeof(DWORD)) {
    return result;
  }
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  if (!shown(registry, window)) {
    return result;
  }
  ++registry.figures.cloak_questions;
  auto* cloaked = static_cast<DWORD*>(value);
  registry.figures.answers_changed += (result >= 0 && *cloaked != 0) ? 1 : 0;
  *cloaked = 0;
  return S_OK;
}

// The copy's IsIconic: such a window is "not minimized".
BOOL WINAPI is_iconic(HWND window) {
  const BOOL truth = IsIconic(window);
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  if (!shown(registry, window)) {
    return truth;
  }
  ++registry.figures.iconic_questions;
  registry.figures.answers_changed += truth != FALSE ? 1 : 0;
  return FALSE;
}

// The copy's IsWindowVisible: such a window is "visible".
BOOL WINAPI is_window_visible(HWND window) {
  const BOOL truth = IsWindowVisible(window);
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  if (!shown(registry, window)) {
    return truth;
  }
  ++registry.figures.visible_questions;
  registry.figures.answers_changed += truth == FALSE ? 1 : 0;
  return TRUE;
}

// The copy's WindowFromPoint: at a point inside a hosted window, the window there is
// the hosted one's (its deepest child at that point), whatever covers that point on
// this screen. A visualizer may ask it to learn whether it can be seen (the built-in
// ones do); the cast is seen on the TV.
HWND WINAPI window_from_point(POINT point) {
  HWND root = nullptr;
  {
    Registry& registry = Registry::instance();
    const MutexLock lock(registry.mutex);
    for (const auto& [window, sink] : registry.sinks) {
      RECT area{};
      if (GetWindowRect(window, &area) != 0 && PtInRect(&area, point) != 0) {
        root = window;
        ++registry.figures.top_questions;
        break;
      }
    }
  }
  if (root == nullptr) {
    return WindowFromPoint(point);
  }
  constexpr int kDeepest = 16;
  HWND at = root;
  for (int depth = 0; depth < kDeepest; ++depth) {
    POINT inside = point;
    ScreenToClient(at, &inside);
    HWND child = ChildWindowFromPointEx(at, inside, CWP_SKIPINVISIBLE);
    if (child == nullptr || child == at) {
      break;
    }
    at = child;
  }
  return at;
}

// Whether `window` is (in) a hosted window.
bool is_hosted(HWND window) {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  return hosted_root(registry, window) != nullptr;
}

// The copy's BeginPaint: a hosted window paints into a canvas of ours instead of the
// screen (nobody sees it there anyway), and the picture is taken when it is done.
//
// All of what is to be painted, not BeginPaint's share of it. BeginPaint hands over only
// what lies on this screen - a hosted window is wider than the screen at 2160p (3600
// pixels on a 2560-pixel laptop screen) - and then forgets the rest: a visualizer drawn
// with GDI (the Spectrogram) drew 71 % of its picture, measured. What Windows keeps to be
// painted is the whole window's (GetUpdateRgn, read before BeginPaint, says so), and that
// is what the visualizer is given, in our canvas, where the screen's edge is nothing.
HDC WINAPI begin_paint(HWND window, PAINTSTRUCT* paint) {
  HRGN update = nullptr;
  if (paint != nullptr && is_hosted(window)) {
    update = CreateRectRgn(0, 0, 0, 0);
    if (update != nullptr && GetUpdateRgn(window, update, FALSE) == ERROR) {
      DeleteObject(update);
      update = nullptr;
    }
  }
  HDC real = BeginPaint(window, paint);
  const auto forget_update = [&update] {
    if (update != nullptr) {
      DeleteObject(update);
      update = nullptr;
    }
  };
  if (real == nullptr || paint == nullptr) {
    forget_update();
    return real;
  }
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  HWND root = hosted_root(registry, window);
  if (root == nullptr) {
    forget_update();
    return real;
  }
  // The canvas is the whole hosted window's picture; this window paints its part of
  // it, at its place, and nothing outside its own area.
  const Sink& sink = registry.sinks.at(root);
  std::unique_ptr<Canvas>& canvas = registry.canvases[root];
  if (canvas == nullptr) {
    canvas = std::make_unique<Canvas>();
  }
  if (!canvas->fit(static_cast<int>(sink.width), static_cast<int>(sink.height))) {
    forget_update();
    return real;
  }
  RECT client{};
  GetClientRect(window, &client);
  POINT place{};
  MapWindowPoints(window, root, &place, 1);
  HDC memory = canvas->memory();
  SetViewportOrgEx(memory, place.x, place.y, nullptr);
  // As on the screen, painting reaches only what Windows says is to be painted (inside
  // the window): the canvas's mirror on the card is brought up to date with just that.
  // What was to be painted (all of it), and BeginPaint's share besides, inside the window.
  RECT wanted{};
  IntersectRect(&wanted, &paint->rcPaint, &client);
  HRGN area = CreateRectRgnIndirect(&wanted);
  if (update != nullptr) {
    HRGN inside = CreateRectRgnIndirect(&client);
    CombineRgn(update, update, inside, RGN_AND);
    DeleteObject(inside);
    CombineRgn(area, area, update, RGN_OR);
    forget_update();
    RECT all{};
    if (GetRgnBox(area, &all) != NULLREGION && EqualRect(&all, &wanted) == FALSE) {
      ++registry.figures.paints_widened;
      paint->rcPaint = all;
    }
  }
  OffsetRgn(area, place.x, place.y);
  SelectClipRgn(memory, area);
  DeleteObject(area);
  canvas->set_real(real);
  paint->hdc = memory;
  return memory;
}

// A hosted window scrolls: what it shows moves on the screen and only the uncovered strip
// is painted again (a scrolling spectrogram moves one column at a time). Its picture in
// our canvas moves the same way, or the canvas would hold only the newest strip. Returns
// what the scroll leaves to be painted, for the whole window (see scroll_area.h) - none if
// the window is not one of ours with a canvas.
std::optional<video::ScrollArea> scroll_canvas(HWND window, int dx, int dy, const RECT* scroll,
                                               const RECT* clip) {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  HWND root = hosted_root(registry, window);
  const auto found = root != nullptr ? registry.canvases.find(root) : registry.canvases.end();
  if (found == registry.canvases.end() || found->second->memory() == nullptr) {
    return std::nullopt;
  }
  RECT client{};
  GetClientRect(window, &client);
  const RECT area = scroll != nullptr ? *scroll : client;
  RECT limit = clip != nullptr ? *clip : client;
  IntersectRect(&limit, &limit, &client);
  const video::ScrollArea left = video::scroll_area(client, scroll, clip, dx, dy);
  // What lands inside the clip, taken from where it was.
  const RECT moved = left.moved;
  if (IsRectEmpty(&moved) != 0) {
    return left;
  }
  POINT place{};
  MapWindowPoints(window, root, &place, 1);
  HDC memory = found->second->memory();
  const int saved = SaveDC(memory);  // (a paint may be under way: its origin and clip stay)
  SetViewportOrgEx(memory, 0, 0, nullptr);
  SelectClipRgn(memory, nullptr);
  BitBlt(memory, place.x + moved.left, place.y + moved.top, moved.right - moved.left,
         moved.bottom - moved.top, memory, place.x + moved.left - dx, place.y + moved.top - dy, SRCCOPY);
  RestoreDC(memory, saved);
  RECT area_on_canvas = area;
  OffsetRect(&area_on_canvas, place.x, place.y);
  RECT limit_on_canvas = limit;
  OffsetRect(&limit_on_canvas, place.x, place.y);
  found->second->card().scrolled(area_on_canvas, limit_on_canvas, dx, dy);
  ++registry.figures.scrolls_ours;
  return left;
}

// What a scroll leaves, as ScrollWindowEx hands it over: into `update` and `updated` if
// given, painted again later if `invalidate`. Returns the region's kind, as it does.
int give_scroll_area(HWND window, const video::ScrollArea& left, HRGN update, RECT* updated, bool invalidate,
                     bool erase) {
  HRGN region = CreateRectRgn(0, 0, 0, 0);
  int kind = NULLREGION;
  for (std::size_t index = 0; index < left.count; ++index) {
    HRGN strip = CreateRectRgnIndirect(&left.uncovered.at(index));
    kind = CombineRgn(region, region, strip, RGN_OR);
    DeleteObject(strip);
  }
  if (update != nullptr) {
    CombineRgn(update, region, nullptr, RGN_COPY);
  }
  if (updated != nullptr) {
    GetRgnBox(region, updated);
  }
  if (invalidate && kind != NULLREGION) {
    InvalidateRgn(window, region, erase ? TRUE : FALSE);
  }
  DeleteObject(region);
  return kind;
}

// A hosted window is cloaked: what it shows on this screen is never seen, and Windows'
// scroll of it would leave the strip to paint at the screen's edge (see scroll_area.h).
// Scrolled in our canvas alone, the strip at the window's own edge - unless child windows
// are to move with it (Windows does that; none of the visualizers measured asks).
int WINAPI scroll_window_ex(HWND window, int dx, int dy, const RECT* scroll, const RECT* clip, HRGN update,
                            RECT* updated, UINT flags) {
  const bool children = (flags & SW_SCROLLCHILDREN) != 0 && GetWindow(window, GW_CHILD) != nullptr;
  if (!children) {
    if (const std::optional<video::ScrollArea> left = scroll_canvas(window, dx, dy, scroll, clip); left) {
      return give_scroll_area(window, *left, update, updated, (flags & SW_INVALIDATE) != 0,
                              (flags & SW_ERASE) != 0);
    }
  } else {
    (void)scroll_canvas(window, dx, dy, scroll, clip);
  }
  return ScrollWindowEx(window, dx, dy, scroll, clip, update, updated, flags);
}

// ScrollWindow: the same, the strip always painted again (and with no `scroll` the
// children move too).
BOOL WINAPI scroll_window(HWND window, int dx, int dy, const RECT* scroll, const RECT* clip) {
  const bool children = scroll == nullptr && GetWindow(window, GW_CHILD) != nullptr;
  if (!children) {
    if (const std::optional<video::ScrollArea> left = scroll_canvas(window, dx, dy, scroll, clip); left) {
      (void)give_scroll_area(window, *left, nullptr, nullptr, true, false);
      return TRUE;
    }
  } else {
    (void)scroll_canvas(window, dx, dy, scroll, clip);
  }
  return ScrollWindow(window, dx, dy, scroll, clip);
}

// What a paint of `window` painted (`area`: in its client area), in its canvas's pixels.
RECT painted_on_canvas(HWND window, HWND root, const RECT& area) {
  RECT client{};
  GetClientRect(window, &client);
  RECT inside{};
  IntersectRect(&inside, &area, &client);
  POINT place{};
  MapWindowPoints(window, root, &place, 1);
  OffsetRect(&inside, place.x, place.y);
  return inside;
}

// A canvas's finished picture to its window's sink: on the graphics card where the sink
// takes pictures there (the canvas's mirror: only what changed goes up), else in memory.
// On the painting thread; no lock held.
void hand_over_canvas(Registry& registry, HWND root, Canvas& canvas) FOC_EXCLUDES(registry.mutex) {
  GdiFlush();
  const Clock::time_point finished = Clock::now();
  const auto width = static_cast<std::uint32_t>(canvas.width());
  const auto height = static_cast<std::uint32_t>(canvas.height());
  if (g_canvas_on_card.load(std::memory_order_relaxed)) {
    if (const std::optional<std::uint64_t> card = card_wanted(registry, root, width, height); card) {
      const ComPtr<ID3D11Device> device = device_on_card(registry, *card);
      const std::optional<video::SharedPicture> picture =
          device != nullptr ? canvas.card().put(*device.Get(), canvas.bits(), canvas.width(), canvas.height())
                            : std::nullopt;
      if (const CanvasCard::Figures done = canvas.card().take_figures(); done.pictures != 0) {
        const MutexLock lock(registry.mutex);
        GraphicsFigures& figures = registry.figures;
        figures.canvas_pictures += done.pictures;
        figures.canvas_whole += done.whole;
        figures.canvas_whole_new += done.whole_new;
        figures.canvas_whole_two_scrolls += done.whole_two_scrolls;
        figures.canvas_whole_painted_outside += done.whole_painted_outside;
        figures.canvas_whole_no_overlap += done.whole_no_overlap;
        figures.canvas_moves += done.moves;
        figures.canvas_rolls += done.rolls;
        figures.canvas_whole_unrolled += done.whole_unrolled;
        figures.canvas_bytes += done.bytes;
      }
      if (picture) {
        note_route(PictureRoute::GdiCard);
        hand_over_shared(registry, root, width, height, *picture, finished, false);
        return;
      }
    }
  }
  note_route(PictureRoute::GdiMemory);
  hand_over(registry, Finished{.window = root,
                               .pixels = canvas.bits(),
                               .pitch = width * static_cast<std::uint32_t>(sizeof(std::uint32_t)),
                               .width = width,
                               .height = height,
                               .red_first = false,
                               .drawn = false,
                               .finished = finished,
                               .started = finished});
}

// The copy's EndPaint: a paint into one of our canvases is finished - its picture
// goes to the window's sink - and the real paint is ended.
BOOL WINAPI end_paint(HWND window, const PAINTSTRUCT* paint) {
  if (paint == nullptr) {
    return EndPaint(window, paint);
  }
  Registry& registry = Registry::instance();
  PAINTSTRUCT real = *paint;
  Canvas* canvas = nullptr;
  Canvas* painted = nullptr;     // frames on demand: the canvas whose painter is held after
  std::shared_ptr<Steps> steps;  // and what it is held by
  HWND root = nullptr;
  {
    const MutexLock lock(registry.mutex);
    root = hosted_root(registry, window);
    const auto found = root != nullptr ? registry.canvases.find(root) : registry.canvases.end();
    if (found != registry.canvases.end() && found->second->memory() == paint->hdc) {
      real.hdc = found->second->real();
      found->second->set_real(nullptr);
      // Back to the whole canvas for whoever paints next.
      SetViewportOrgEx(found->second->memory(), 0, 0, nullptr);
      SelectClipRgn(found->second->memory(), nullptr);
      found->second->card().painted(painted_on_canvas(window, root, paint->rcPaint));
      const Sink* sink = sink_of(registry, window);
      // While the graphics card gives the window's pictures, its painting is not one.
      const Clock::time_point now = Clock::now();
      constexpr std::chrono::milliseconds kEarly{2};
      bool due = false;
      if (sink != nullptr && sink->sink != nullptr && sink->steps->on()) {
        // Frames on demand: the painting done for the latest ask - never once the
        // graphics card has given this window's pictures.
        if (sink->last_drawn == Clock::time_point{}) {
          steps = sink->steps;
          painted = found->second.get();
          due = video::step_rules::taken(painted->let_go_for(), steps->answered());
          if (due) {
            steps->answer(painted->let_go_for());
          }
        }
      } else {
        due = sink != nullptr && sink->sink != nullptr && now - sink->last_drawn >= kDrawnLasts &&
              now - found->second->last_taken() >=
                  (sink->every > Clock::duration::zero() ? sink->every : registry.every) - kEarly;
      }
      if (due) {
        found->second->set_last_taken(now);
        canvas = found->second.get();
        ++registry.figures.presents;
      }
    }
  }
  if (canvas != nullptr) {
    hand_over_canvas(registry, root, *canvas);
  }
  const BOOL ended = EndPaint(window, &real);
  if (steps != nullptr && painted != nullptr) {
    t_draws = true;  // its frame waits are cut short, as a presenting thread's are
    t_steps = steps;
    hold_for_step(*steps, painted->let_go_for());
  }
  return ended;
}

// ---- "Tell me when nobody can see me": accepted, and never told. A visualizer told
// that would stop drawing; the cast is seen on the TV whatever this screen does.
constexpr DWORD kMutedCookie = 0x666F6300;  // what is handed back as the registration

void count_muted() {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  ++registry.figures.muted;
}

HRESULT STDMETHODCALLTYPE register_occlusion_window(IDXGIFactory2* /*factory*/, HWND /*window*/,
                                                    UINT /*message*/, DWORD* cookie) {
  count_muted();
  if (cookie != nullptr) {
    *cookie = kMutedCookie;
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE register_occlusion_event(IDXGIFactory2* /*factory*/, HANDLE /*event*/,
                                                   DWORD* cookie) {
  count_muted();
  if (cookie != nullptr) {
    *cookie = kMutedCookie;
  }
  return S_OK;
}

void STDMETHODCALLTYPE unregister_occlusion(IDXGIFactory2* /*factory*/, DWORD /*cookie*/) {}

BOOL WINAPI register_session_notification(HWND /*window*/, DWORD /*flags*/) {
  count_muted();
  return TRUE;
}

BOOL WINAPI register_session_notification_ex(HANDLE /*server*/, HWND /*window*/, DWORD /*flags*/) {
  count_muted();
  return TRUE;
}

BOOL WINAPI unregister_session_notification(HWND /*window*/) {
  return TRUE;
}

BOOL WINAPI unregister_session_notification_ex(HANDLE /*server*/, HWND /*window*/) {
  return TRUE;
}

HPOWERNOTIFY WINAPI register_power_notification(HANDLE /*recipient*/, LPCGUID /*setting*/, DWORD /*flags*/) {
  count_muted();
  static char registration = 0;  // any address will do: it is only handed back
  return &registration;
}

BOOL WINAPI unregister_power_notification(HPOWERNOTIFY /*registration*/) {
  return TRUE;
}

// ---- Waiting for the screen: when the wait returns at once (nothing is composed), the
// rest of a picture's time is waited out here instead, so that the visualizer does not
// spin.
void wait_out(Clock::time_point began) {
  constexpr std::chrono::microseconds kAtOnce{500};
  if (Clock::now() - began >= kAtOnce) {
    return;
  }
  Registry& registry = Registry::instance();
  Clock::duration every{};
  {
    const MutexLock lock(registry.mutex);
    every = registry.every;
    ++registry.figures.paced;
  }
  // Frames on demand: short while a picture is wanted, else until one next is.
  switch (step_pause(1)) {
    case Pause::Short:
      (void)short_wait({}, FALSE);
      return;
    case Pause::UntilNextAsk:
      WaitForSingleObject(t_next_ask,
                          static_cast<DWORD>(std::chrono::ceil<std::chrono::milliseconds>(every).count()));
      return;
    case Pause::AsAsked:
      break;
  }
  wait_precisely(every);
}

HRESULT WINAPI dwm_flush() {
  const Clock::time_point began = Clock::now();
  const HRESULT result = DwmFlush();
  wait_out(began);
  return result;
}

using CompositorWaitFunction = DWORD(WINAPI*)(UINT, const HANDLE*, DWORD);

// DCompositionWaitForCompositorClock, looked up (it is newer than some systems).
DWORD WINAPI compositor_wait(UINT count, const HANDLE* handles, DWORD timeout) {
  static void* const found = reinterpret_cast<void*>(
      GetProcAddress(GetModuleHandleW(L"dcomp.dll"), "DCompositionWaitForCompositorClock"));
  static const auto real = reinterpret_cast<CompositorWaitFunction>(found);
  const Clock::time_point began = Clock::now();
  const DWORD result = real != nullptr ? real(count, handles, timeout) : WAIT_TIMEOUT;
  // Woken by one of its own handles: that is not the screen's doing.
  if (result >= WAIT_OBJECT_0 + count || result < WAIT_OBJECT_0) {
    wait_out(began);
  }
  return result;
}

// The copy's GetTopWindow: asked about the whole desktop, there is nothing on top. A
// visualizer may walk down from the top window to its own and stop drawing while
// what it passes covers it (the Spectrum Analyzer does); the cast is watched on the
// TV, whatever covers this screen.
HWND WINAPI top_window(HWND parent) {
  if (parent != nullptr) {
    return GetTopWindow(parent);
  }
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  ++registry.figures.top_questions;
  return nullptr;
}

// ---- OpenGL: the back buffer at SwapBuffers is the finished picture.

// The first graphics card's id (where pictures read back are drawn when no sink wants a
// card).
std::optional<std::uint64_t> first_card() {
  ComPtr<IDXGIFactory1> factory;
  ComPtr<IDXGIAdapter1> adapter;
  DXGI_ADAPTER_DESC1 description{};
  if (CreateDXGIFactory1(IID_IDXGIFactory1, reinterpret_cast<void**>(factory.GetAddressOf())) < 0 ||
      factory->EnumAdapters1(0, adapter.GetAddressOf()) < 0 || adapter->GetDesc1(&description) < 0) {
    return std::nullopt;
  }
  return video::card_id(description.AdapterLuid);
}

// The interop texture of `target`'s context, at this size: on the card the window's sink
// takes pictures on (else the first card: read back). Null if it cannot be had.
GlInterop* gl_interop(Registry& registry, Registry::GlTarget& target FOC_LIFETIMEBOUND, HWND root, UINT width,
                      UINT height) FOC_EXCLUDES(registry.mutex) {
  if (target.failed) {
    return nullptr;
  }
  if (!g_gl_interop.load(std::memory_order_relaxed)) {
    target.failed = true;  // (a test aid: as with a driver that has none)
    VideoBoard::instance().add_event("Picture: OpenGL's hand-over to Direct3D is switched off (a test aid)");
    return nullptr;
  }
  if (target.interop != nullptr && target.interop->width() == width && target.interop->height() == height) {
    return target.interop.get();
  }
  target.interop.reset();
  std::optional<std::uint64_t> card = card_wanted(registry, root, width, height);
  if (!card) {
    card = first_card();
  }
  const ComPtr<ID3D11Device> device = card ? device_on_card(registry, *card) : nullptr;
  std::string why = "no Direct3D device";
  if (device != nullptr) {
    target.interop = GlInterop::make(*device.Get(), width, height, why);
  }
  if (target.interop == nullptr) {
    target.failed = true;
    VideoBoard::instance().add_event(
        "Picture: an OpenGL visualizer's pictures cannot be handed to Direct3D (" + why +
        "); they are read into memory instead");
    return nullptr;
  }
  {
    const MutexLock lock(registry.mutex);
    ++registry.figures.gl_contexts;
  }
  VideoBoard::instance().add_event(
      "Picture: an OpenGL visualizer hands its pictures over where it presents (" +
      target.interop->renderer() + ")");
  return target.interop.get();
}

// Without the interop: the back buffer read into memory through pixel buffers (the
// picture of two presents ago; frames on demand: this one), and handed to the sink.
void read_gl_picture(Registry& registry, Registry::GlTarget& target, HWND root, std::uint32_t width,
                     std::uint32_t height) FOC_EXCLUDES(registry.mutex) {
  if (target.unreadable) {
    return;
  }
  if (target.readback == nullptr || target.readback->width() != width ||
      target.readback->height() != height) {
    std::string why;
    target.readback = GlReadback::make(width, height, why);
    if (target.readback == nullptr) {
      target.unreadable = true;
      VideoBoard::instance().add_event("Picture: an OpenGL visualizer's pictures cannot be read either (" +
                                       why + "); its window is read instead");
      return;
    }
    VideoBoard::instance().add_event(
        "Picture: an OpenGL visualizer's pictures are read through pixel buffers");
  }
  const Clock::time_point started = Clock::now();
  if (const std::optional<GlReadback::Picture> picture = target.readback->take(stepping()); picture) {
    note_route(PictureRoute::OpenGlPixelBuffers);
    hand_over(registry, Finished{.window = root,
                                 .pixels = picture->pixels,
                                 .pitch = picture->pitch,
                                 .width = width,
                                 .height = height,
                                 .red_first = false,
                                 .drawn = true,
                                 .finished = picture->finished,
                                 .started = started});
    target.readback->done();
  }
}

// The back buffer drawn straight into a texture of the shared ring, where the sink takes
// pictures on the interop's card: handed over with no copy after it. False: not here
// (the picture then goes by the interop's own texture, as before).
bool share_gl(Registry& registry, Registry::GlTarget& target, Chain& state, GlInterop& interop, UINT width,
              UINT height) FOC_EXCLUDES(registry.mutex, registry.taking) {
  if (target.no_direct || state.cannot_share || !g_gl_direct.load(std::memory_order_relaxed)) {
    return false;
  }
  const Clock::time_point started = Clock::now();
  state.drawn_width = width;
  state.drawn_height = height;
  const std::optional<std::uint64_t> wanted = card_wanted(registry, state.window, width, height);
  if (!wanted || video::card_of(interop.device()) != wanted) {
    return false;
  }
  if (!state.shared.ready(interop.device(), width, height, DXGI_FORMAT_B8G8R8A8_UNORM)) {
    state.cannot_share = state.shared.broken();
    return false;
  }
  const std::optional<video::SharedPictureRing::Writing> writing = state.shared.begin();
  if (!writing) {
    return true;  // no texture free just then: this picture is skipped
  }
  if (!interop.take_into(*writing->texture)) {
    state.shared.give_up(writing->slot);
    target.no_direct = true;  // (this driver will not: not tried again for this context)
    VideoBoard::instance().add_event(std::format(
        "Picture: OpenGL cannot draw into the shared textures here ({}); its pictures are copied into them",
        interop.refused()));
    return false;
  }
  const video::SharedPicture picture = state.shared.end(writing->slot);
  note_route(PictureRoute::OpenGlDirect);
  hand_over_shared(registry, state.window, width, height, picture, started);
  return true;
}

// Before an OpenGL visualizer's SwapBuffers: its picture, when one is due. Returns what
// is kept for its context (null: it does not draw in a hosted window).
Chain* take_gl_picture(HDC dc) {
  HGLRC context = current_gl_context();
  HWND window = WindowFromDC(dc);
  if (context == nullptr || window == nullptr || current_gl_dc() != dc) {
    return nullptr;
  }
  Registry& registry = Registry::instance();
  Registry::GlTarget* target = nullptr;
  HWND root = nullptr;
  {
    const MutexLock lock(registry.mutex);
    root = hosted_root(registry, window);
    if (root == nullptr) {
      return nullptr;  // not drawing in a window of ours
    }
    std::unique_ptr<Registry::GlTarget>& slot = registry.gl_targets[context];
    if (slot == nullptr) {
      slot = std::make_unique<Registry::GlTarget>();
      slot->dc = dc;
      slot->window = window;
      slot->pixel_format = GetPixelFormat(dc);
      auto chain = std::make_unique<Chain>();
      chain->window = root;
      registry.chains[static_cast<const void*>(context)] = std::move(chain);
    }
    target = slot.get();
  }
  const Watched found = watched(registry, context);
  if (found.state == nullptr || !found.due) {
    return found.state;
  }
  RECT client{};
  GetClientRect(window, &client);
  if (client.right <= 0 || client.bottom <= 0) {
    return found.state;
  }
  GlInterop* interop =
      gl_interop(registry, *target, root, static_cast<UINT>(client.right), static_cast<UINT>(client.bottom));
  present_gl_at_once();
  if (interop != nullptr) {
    if (share_gl(registry, *target, *found.state, *interop, static_cast<UINT>(client.right),
                 static_cast<UINT>(client.bottom))) {
      return found.state;
    }
    if (interop->take()) {
      capture(registry, interop->texture(), *found.state);
      // (It went on as a Direct3D picture does: named for where it came from.)
      note_route(g_route.load(std::memory_order_relaxed) == PictureRoute::Direct3dReadback
                     ? PictureRoute::OpenGlReadback
                     : PictureRoute::OpenGlShared);
    }
  } else {
    read_gl_picture(registry, *target, root, static_cast<std::uint32_t>(client.right),
                    static_cast<std::uint32_t>(client.bottom));
  }
  return found.state;
}

BOOL WINAPI swap_buffers(HDC dc) {
  Chain* state = take_gl_picture(dc);
  const BOOL result = SwapBuffers(dc);
  if (state != nullptr) {
    // As after a Direct3D present: held while nothing is cast, held between frames on
    // demand, and never left to spin.
    pace(*state);
  }
  return result;
}

// A window of ours, never shown, with a pixel format of a visualizer's window: a context
// made for that format can be made current on its device context after the visualizer's
// own window has gone.
class StandIn {
 public:
  explicit StandIn(int pixel_format)
      : window_(
            CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, nullptr, nullptr)) {
    if (window_ == nullptr) {
      return;
    }
    dc_ = GetDC(window_);
    PIXELFORMATDESCRIPTOR description{};
    if (dc_ != nullptr && (DescribePixelFormat(dc_, pixel_format, sizeof(description), &description) == 0 ||
                           SetPixelFormat(dc_, pixel_format, &description) == FALSE)) {
      ReleaseDC(window_, dc_);
      dc_ = nullptr;
    }
  }
  ~StandIn() {
    if (dc_ != nullptr) {
      ReleaseDC(window_, dc_);
    }
    if (window_ != nullptr) {
      DestroyWindow(window_);
    }
  }
  StandIn(const StandIn&) = delete;
  StandIn& operator=(const StandIn&) = delete;
  StandIn(StandIn&&) = delete;
  StandIn& operator=(StandIn&&) = delete;
  [[nodiscard]] HDC dc() const noexcept { return dc_; }

 private:
  HWND window_ = nullptr;
  HDC dc_ = nullptr;
};

// What was kept for an OpenGL context goes, with the context current (made so for it if
// it is not, and what was current put back). False: it could not be made current here -
// what OpenGL itself holds for us (the registered texture, the opened device) stays
// with the context.
bool let_go_of_gl(HGLRC context, Registry::GlTarget& target) {
  if (target.interop == nullptr && target.readback == nullptr) {
    return true;
  }
  HGLRC current = current_gl_context();
  HDC current_dc = current_gl_dc();
  // A visualizer usually deletes its context when it is current no more and what it drew
  // to has been released: then on its window again, or - the window gone too - on a
  // window of ours with the same pixel format.
  bool usable = current == context;
  if (!usable) {
    usable = make_gl_current(target.dc, context);
  }
  HDC again = nullptr;
  if (!usable && IsWindow(target.window) != 0) {
    again = GetDC(target.window);
    usable = again != nullptr && make_gl_current(again, context);
  }
  std::optional<StandIn> stand_in;
  if (!usable && target.pixel_format != 0) {
    stand_in.emplace(target.pixel_format);
    usable = stand_in->dc() != nullptr && make_gl_current(stand_in->dc(), context);
  }
  target.interop.reset();
  target.readback.reset();
  if (usable && current != context) {
    make_gl_current(current_dc, current);
  }
  if (again != nullptr) {
    ReleaseDC(target.window, again);
  }
  return usable;
}

// A visualizer lets go of an OpenGL context: what was kept for it goes first, while the
// context still is (made current for it if it is not).
BOOL WINAPI delete_gl_context(HGLRC context) {
  Registry& registry = Registry::instance();
  std::unique_ptr<Registry::GlTarget> target;
  {
    const MutexLock lock(registry.mutex);
    if (const auto found = registry.gl_targets.find(context); found != registry.gl_targets.end()) {
      target = std::move(found->second);
      registry.gl_targets.erase(found);
    }
    registry.chains.erase(static_cast<const void*>(context));
  }
  if (target != nullptr && !let_go_of_gl(context, *target)) {
    VideoBoard::instance().add_event(
        "Picture: what OpenGL held for a visualizer's pictures could not be let go of with its context");
  }
  return delete_gl(context) ? TRUE : FALSE;
}

// NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-owning-memory)

}  // namespace

void watch_copy_graphics(HMODULE copy, HWND main_window) {
  {
    Registry& registry = Registry::instance();
    const MutexLock lock(registry.mutex);
    if (std::ranges::find(registry.main_windows, main_window) == registry.main_windows.end()) {
      registry.main_windows.push_back(main_window);
    }
  }
  // The functions' addresses, as an import table holds them.
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
  const std::array<video::ImportRedirect, 31> redirects{
      video::ImportRedirect{.library = "GDI32.dll",
                            .function = "SwapBuffers",
                            .replacement = reinterpret_cast<void*>(&swap_buffers)},
      video::ImportRedirect{.library = "OPENGL32.dll",
                            .function = "wglDeleteContext",
                            .replacement = reinterpret_cast<void*>(&delete_gl_context)},
      video::ImportRedirect{.library = "USER32.dll",
                            .function = "IsIconic",
                            .replacement = reinterpret_cast<void*>(&is_iconic)},
      video::ImportRedirect{.library = "USER32.dll",
                            .function = "IsWindowVisible",
                            .replacement = reinterpret_cast<void*>(&is_window_visible)},
      video::ImportRedirect{.library = "USER32.dll",
                            .function = "GetTopWindow",
                            .replacement = reinterpret_cast<void*>(&top_window)},
      video::ImportRedirect{.library = "USER32.dll",
                            .function = "WindowFromPoint",
                            .replacement = reinterpret_cast<void*>(&window_from_point)},
      video::ImportRedirect{.library = "USER32.dll",
                            .function = "BeginPaint",
                            .replacement = reinterpret_cast<void*>(&begin_paint)},
      video::ImportRedirect{.library = "USER32.dll",
                            .function = "EndPaint",
                            .replacement = reinterpret_cast<void*>(&end_paint)},
      video::ImportRedirect{.library = "USER32.dll",
                            .function = "ScrollWindowEx",
                            .replacement = reinterpret_cast<void*>(&scroll_window_ex)},
      video::ImportRedirect{.library = "USER32.dll",
                            .function = "ScrollWindow",
                            .replacement = reinterpret_cast<void*>(&scroll_window)},
      video::ImportRedirect{.library = "dxgi.dll",
                            .function = "CreateDXGIFactory2",
                            .replacement = reinterpret_cast<void*>(&create_factory2)},
      video::ImportRedirect{.library = "dxgi.dll",
                            .function = "CreateDXGIFactory1",
                            .replacement = reinterpret_cast<void*>(&create_factory1)},
      video::ImportRedirect{.library = "dxgi.dll",
                            .function = "CreateDXGIFactory",
                            .replacement = reinterpret_cast<void*>(&create_factory)},
      video::ImportRedirect{.library = "d3d11.dll",
                            .function = "D3D11CreateDevice",
                            .replacement = reinterpret_cast<void*>(&create_device)},
      video::ImportRedirect{.library = "d3d11.dll",
                            .function = "D3D11CreateDeviceAndSwapChain",
                            .replacement = reinterpret_cast<void*>(&create_device_and_chain)},
      video::ImportRedirect{.library = "WTSAPI32.dll",
                            .function = "WTSRegisterSessionNotification",
                            .replacement = reinterpret_cast<void*>(&register_session_notification)},
      video::ImportRedirect{.library = "WTSAPI32.dll",
                            .function = "WTSRegisterSessionNotificationEx",
                            .replacement = reinterpret_cast<void*>(&register_session_notification_ex)},
      video::ImportRedirect{.library = "WTSAPI32.dll",
                            .function = "WTSUnRegisterSessionNotification",
                            .replacement = reinterpret_cast<void*>(&unregister_session_notification)},
      video::ImportRedirect{.library = "WTSAPI32.dll",
                            .function = "WTSUnRegisterSessionNotificationEx",
                            .replacement = reinterpret_cast<void*>(&unregister_session_notification_ex)},
      video::ImportRedirect{.library = "USER32.dll",
                            .function = "RegisterPowerSettingNotification",
                            .replacement = reinterpret_cast<void*>(&register_power_notification)},
      video::ImportRedirect{.library = "USER32.dll",
                            .function = "UnregisterPowerSettingNotification",
                            .replacement = reinterpret_cast<void*>(&unregister_power_notification)},
      video::ImportRedirect{.library = "KERNEL32.dll",
                            .function = "WaitForSingleObject",
                            .replacement = reinterpret_cast<void*>(&wait_single)},
      video::ImportRedirect{.library = "KERNEL32.dll",
                            .function = "WaitForSingleObjectEx",
                            .replacement = reinterpret_cast<void*>(&wait_single_ex)},
      video::ImportRedirect{.library = "KERNEL32.dll",
                            .function = "WaitForMultipleObjects",
                            .replacement = reinterpret_cast<void*>(&wait_multiple)},
      video::ImportRedirect{.library = "KERNEL32.dll",
                            .function = "WaitForMultipleObjectsEx",
                            .replacement = reinterpret_cast<void*>(&wait_multiple_ex)},
      video::ImportRedirect{
          .library = "KERNEL32.dll", .function = "Sleep", .replacement = reinterpret_cast<void*>(&sleep_for)},
      video::ImportRedirect{.library = "KERNEL32.dll",
                            .function = "SleepEx",
                            .replacement = reinterpret_cast<void*>(&sleep_for_ex)},
      video::ImportRedirect{.library = "dwmapi.dll",
                            .function = "DwmFlush",
                            .replacement = reinterpret_cast<void*>(&dwm_flush)},
      video::ImportRedirect{.library = "dcomp.dll",
                            .function = "DCompositionWaitForCompositorClock",
                            .replacement = reinterpret_cast<void*>(&compositor_wait)},
      // D2D1CreateFactory, which modules import by number.
      video::ImportRedirect{.library = "d2d1.dll",
                            .function = "#1",
                            .replacement = reinterpret_cast<void*>(&create_d2d_factory)},
      video::ImportRedirect{.library = "dwmapi.dll",
                            .function = "DwmGetWindowAttribute",
                            .replacement = reinterpret_cast<void*>(&window_attribute)}};
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  (void)video::redirect_imports(copy, redirects);
}

void set_picture_speed(double speed) noexcept {
  g_picture_speed.store(std::max(speed, 1.0), std::memory_order_relaxed);
}

namespace {

// After the wait with no picture captured: the devices go (made again for the next picture).
void let_go_idle_devices() {
  Registry& registry = Registry::instance();
  std::map<std::uint64_t, ComPtr<ID3D11Device>> devices;
  {
    const MutexLock taking(registry.taking);
    const MutexLock lock(registry.mutex);
    if (!registry.sinks.empty() || !registry.canvases.empty()) {
      return;  // a picture is captured again
    }
    devices.swap(registry.devices);
  }
  if (devices.empty()) {
    return;
  }
  holdings::set(holdings::Part::CardDevice, holdings::State::LettingGo, "no picture captured for the wait");
  devices.clear();  // (here, outside the locks; whatever else holds one keeps it until it is done)
  holdings::set(holdings::Part::CardDevice, holdings::State::None);
}

// The most frequent of the sinks' rates (none: sixty a second) - what a wait not told whose picture
// it is for paces by.
void refresh_every(Registry& registry) FOC_REQUIRES(registry.mutex) {
  Clock::duration most = kSixtyAsecond;
  bool any = false;
  for (const auto& [window, sink] : registry.sinks) {
    if (sink.every > Clock::duration::zero()) {
      most = any ? std::min(most, sink.every) : sink.every;
      any = true;
    }
  }
  registry.every = most;
}

// A window's sink set or (null) removed, under the registry's locks.
void set_sink_locked(Registry& registry, HWND window, std::uint32_t width, std::uint32_t height,
                     PictureSink* sink, std::chrono::microseconds every) FOC_REQUIRES(registry.mutex) {
  if (sink == nullptr) {
    registry.sinks.erase(window);
    std::erase_if(registry.canvases, [window](const auto& entry) {
      return entry.first == window || IsChild(window, entry.first) != 0 || IsWindow(entry.first) == 0;
    });
  } else {
    auto wake = std::make_shared<Wake>();
    auto steps = std::make_shared<Steps>();
    registry.sinks.insert_or_assign(window, Sink{.width = width,
                                                 .height = height,
                                                 .sink = sink,
                                                 .idle = false,
                                                 .wake = std::move(wake),
                                                 .steps = std::move(steps),
                                                 .every = std::chrono::duration_cast<Clock::duration>(every),
                                                 .next_due = {},
                                                 .last_drawn = {}});
  }
  refresh_every(registry);
}

}  // namespace

void set_picture_sink(HWND window, std::uint32_t width, std::uint32_t height, PictureSink* sink,
                      std::chrono::microseconds every) {
  Registry& registry = Registry::instance();
  bool devices_idle = false;  // no picture captured any more, a device kept
  bool devices_used = false;  // a picture to capture, a device there
  {
    const MutexLock taking(registry.taking);  // no picture is being handed over meanwhile
    const MutexLock lock(registry.mutex);
    set_sink_locked(registry, window, width, height, sink, every);
    devices_idle = registry.sinks.empty() && !registry.devices.empty();
    devices_used = !registry.sinks.empty() && !registry.devices.empty();
  }
  // (Told and timed after the locks: the record writes to a file.)
  if (devices_idle) {
    const std::chrono::milliseconds wait = delays::get(delays::Delay::CardDevice);
    holdings::set(holdings::Part::CardDevice, holdings::State::Kept, "no picture captured: kept for the next",
                  std::chrono::steady_clock::now() + wait);
    registry.device_wait.arm(wait);
  } else if (devices_used) {
    registry.device_wait.cancel();
    holdings::set(holdings::Part::CardDevice, holdings::State::InUse, "pictures captured on it");
  }
}

void set_picture_size(HWND window, std::uint32_t width, std::uint32_t height) {
  Registry& registry = Registry::instance();
  const MutexLock taking(registry.taking);  // no picture is being handed over meanwhile
  const MutexLock lock(registry.mutex);
  const auto found = registry.sinks.find(window);
  if (found != registry.sinks.end()) {
    found->second.width = width;
    found->second.height = height;
  }
}

void set_picture_idle(HWND window, bool idle) {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  const auto found = registry.sinks.find(window);
  if (found == registry.sinks.end()) {
    return;
  }
  found->second.idle = idle;
  found->second.wake->set_idle(idle);
}

void set_picture_due(HWND window, std::chrono::steady_clock::time_point due) {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  const auto found = registry.sinks.find(window);
  if (found != registry.sinks.end()) {
    found->second.next_due = due;
  }
}

void set_gl_direct(bool on) noexcept {
  g_gl_direct.store(on, std::memory_order_relaxed);
}

void set_gl_interop(bool on) noexcept {
  g_gl_interop.store(on, std::memory_order_relaxed);
}

void set_canvas_on_card(bool on) noexcept {
  g_canvas_on_card.store(on, std::memory_order_relaxed);
}

void forget_pictures_of(HWND window) {
  Registry& registry = Registry::instance();
  std::vector<std::unique_ptr<Chain>> gone;  // (let go of after the lock)
  std::vector<std::pair<HGLRC, std::unique_ptr<Registry::GlTarget>>> gone_gl;
  {
    const MutexLock lock(registry.mutex);
    for (auto entry = registry.chains.begin(); entry != registry.chains.end();) {
      if (entry->second->drew_for == window ||
          (entry->second->window != nullptr && entry->second->window == window)) {
        // An OpenGL context's (its records are kept under the same key): the texture
        // its pictures went into goes too. What OpenGL itself holds for it went with
        // the context, or goes with it.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): a key, never written through
        auto* const context = static_cast<HGLRC>(const_cast<void*>(entry->first));
        if (const auto target = registry.gl_targets.find(context); target != registry.gl_targets.end()) {
          gone_gl.emplace_back(context, std::move(target->second));
          registry.gl_targets.erase(target);
        }
        gone.push_back(std::move(entry->second));
        entry = registry.chains.erase(entry);
        ++registry.figures.let_go;
      } else {
        ++entry;
      }
    }
  }
  // A context its visualizer did not delete (it would have gone through
  // delete_gl_context): this is the copy's thread, where it may still be current.
  for (auto& [context, target] : gone_gl) {
    if (!let_go_of_gl(context, *target)) {
      VideoBoard::instance().add_event(
          "Picture: what OpenGL held for a visualizer's pictures could not be let go of (its context "
          "outlived its window)");
    }
  }
}

void set_picture_stepped(HWND window, bool stepped) {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  if (const auto found = registry.sinks.find(window); found != registry.sinks.end()) {
    found->second.steps->set_on(stepped);
  }
}

std::uint64_t ask_picture(HWND window) {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  if (const auto found = registry.sinks.find(window); found != registry.sinks.end()) {
    return found->second.steps->ask();
  }
  return 0;
}

void release_copy_graphics() {
  Registry& registry = Registry::instance();
  registry.device_wait.stop();  // (no call while the process ends: the driver's threads go first)
  std::map<const void*, std::unique_ptr<Chain>> chains;
  std::map<HWND, std::unique_ptr<Canvas>> canvases;
  std::map<std::uint64_t, ComPtr<ID3D11Device>> devices;
  {
    const MutexLock taking(registry.taking);
    const MutexLock lock(registry.mutex);
    chains.swap(registry.chains);
    canvases.swap(registry.canvases);
    devices.swap(registry.devices);
    registry.sinks.clear();
  }
  // Let go here, outside the locks, while the driver's threads still run.
}

void note_window_read() noexcept {
  note_route(PictureRoute::WindowRead);
}

GraphicsFigures graphics_figures() {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  GraphicsFigures figures = registry.figures;
  figures.route = g_route.load(std::memory_order_relaxed);
  return figures;
}

}  // namespace foc
