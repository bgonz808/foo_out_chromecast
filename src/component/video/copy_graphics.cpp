#include "copy_graphics.h"

#include <SDK/foobar2000.h>

#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <vector>

#include "core/attributes.h"
#include "core/sync.h"
#include "core/video/host/import_redirect.h"

namespace foc {
namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

// Entries copied from an object's table of functions: more than the largest of the
// interfaces concerned has.
constexpr std::size_t kTableEntries = 64;
// Positions in the tables (IDXGIFactory2, IDXGISwapChain1).
constexpr std::size_t kCreateSwapChainForHwnd = 15;
constexpr std::size_t kCreateSwapChainForComposition = 24;
constexpr std::size_t kPresent = 8;
constexpr std::size_t kPresent1 = 22;
// Staging textures per swap chain: a picture is read back two presents after it was
// copied, when the graphics card has long finished the copy.
constexpr std::size_t kStagingSlots = 3;
constexpr UINT kPresentTestOnly = DXGI_PRESENT_TEST;

struct Sink {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  PictureSink* sink = nullptr;
};

struct Chain {
  void** original = nullptr;  // the object's own table of functions
  HWND window = nullptr;      // null for a swap chain made for composition
  ComPtr<ID3D11DeviceContext> context;
  std::array<ComPtr<ID3D11Texture2D>, kStagingSlots> staging;
  std::array<bool, kStagingSlots> pending{};
  std::size_t next = 0;
  UINT width = 0;
  UINT height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

class Registry {
 public:
  static Registry& instance() {
    static Registry registry;
    return registry;
  }

  Mutex mutex;
  std::map<HWND, Sink> sinks FOC_GUARDED_BY(mutex);
  std::map<const void*, std::unique_ptr<Chain>> chains FOC_GUARDED_BY(mutex);
  std::map<const void*, void**> factories FOC_GUARDED_BY(mutex);
  // The private tables, kept for as long as foobar2000 runs: the objects using them
  // may live that long.
  std::vector<std::unique_ptr<std::array<void*, kTableEntries>>> tables FOC_GUARDED_BY(mutex);
  GraphicsFigures figures FOC_GUARDED_BY(mutex);
  HWND main_window FOC_GUARDED_BY(mutex) = nullptr;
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

// The sink whose window is this size: for a swap chain that has no window.
Sink* sink_of_size(Registry& registry, UINT width, UINT height) FOC_REQUIRES(registry.mutex) {
  for (auto& [window, sink] : registry.sinks) {
    if (sink.width == width && sink.height == height && sink.sink != nullptr) {
      return &sink;
    }
  }
  return nullptr;
}

// Windows' COM objects are reached through their tables of functions; giving one
// object a table of its own, and calling the functions it replaces, means casting
// between those tables and function pointers. This is the whole point of the code
// below, so the rules against it are lifted here.
// NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-owning-memory)

// Gives `object` its own copy of its table of functions; returns the original.
void** private_table(Registry& registry, void* object) FOC_REQUIRES(registry.mutex) {
  auto** slot = static_cast<void***>(object);
  void** original = *slot;
  auto table = std::make_unique<std::array<void*, kTableEntries>>();
  std::copy_n(original, kTableEntries, table->begin());
  *slot = table->data();
  registry.tables.push_back(std::move(table));
  return original;
}

// Copies the back buffer into the staging ring, and hands the picture copied two
// presents ago to the window's sink.
void capture(Registry& registry, IDXGISwapChain& chain, Chain& state) FOC_REQUIRES(registry.mutex) {
  constexpr std::uint32_t kMicrosPerSecond = 1000000;
  const Clock::time_point started = Clock::now();
  ComPtr<ID3D11Texture2D> back;
  if (chain.GetBuffer(0, IID_ID3D11Texture2D, reinterpret_cast<void**>(back.GetAddressOf())) < 0 ||
      back == nullptr) {
    return;  // not Direct3D 11
  }
  D3D11_TEXTURE2D_DESC description{};
  back->GetDesc(&description);
  const bool red_first = description.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
  if (description.SampleDesc.Count != 1 || (description.Format != DXGI_FORMAT_B8G8R8A8_UNORM && !red_first)) {
    return;
  }
  const Sink* sink = state.window != nullptr ? sink_of(registry, state.window)
                                             : sink_of_size(registry, description.Width, description.Height);
  if (sink == nullptr || sink->sink == nullptr) {
    ++registry.figures.unmatched;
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
  const std::size_t oldest = (state.next + 1) % kStagingSlots;
  state.next = oldest;
  if (!state.pending.at(oldest)) {
    return;
  }
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (state.context->Map(state.staging.at(oldest).Get(), 0, D3D11_MAP_READ, 0, &mapped) < 0) {
    return;
  }
  sink->sink->take(static_cast<const std::byte*>(mapped.pData), mapped.RowPitch, state.width, state.height,
                   red_first);
  state.context->Unmap(state.staging.at(oldest).Get(), 0);
  state.pending.at(oldest) = false;
  ++registry.figures.captured;
  registry.figures.longest_capture_us =
      std::max(registry.figures.longest_capture_us,
               static_cast<std::uint32_t>(std::min<long long>(
                   std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count(),
                   kMicrosPerSecond)));
}

// Before a watched swap chain shows a picture: take it (unless the call only tests
// whether presenting would work). Returns the original Present to call.
void* const* before_present(IDXGISwapChain* chain, UINT flags) {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  const auto found = registry.chains.find(chain);
  if (found == registry.chains.end()) {
    return nullptr;
  }
  ++registry.figures.presents;
  if ((flags & kPresentTestOnly) == 0) {
    capture(registry, *chain, *found->second);
  }
  return found->second->original;
}

// "Occluded" means "nobody can see this window": true for a cloaked one, and a
// reason for a visualiser to stop drawing. Hosted windows' visualisers are not told.
HRESULT after_present(HRESULT result) {
  if (result == DXGI_STATUS_OCCLUDED) {
    Registry& registry = Registry::instance();
    const MutexLock lock(registry.mutex);
    ++registry.figures.occlusion_hidden;
    return S_OK;
  }
  return result;
}

using PresentFunction = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Function = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT,
                                                     const DXGI_PRESENT_PARAMETERS*);

HRESULT STDMETHODCALLTYPE present(IDXGISwapChain* chain, UINT interval, UINT flags) {
  void* const* original = before_present(chain, flags);
  if (original == nullptr) {
    return E_UNEXPECTED;
  }
  return after_present(reinterpret_cast<PresentFunction>(original[kPresent])(chain, interval, flags));
}

HRESULT STDMETHODCALLTYPE present1(IDXGISwapChain1* chain, UINT interval, UINT flags,
                                   const DXGI_PRESENT_PARAMETERS* parameters) {
  void* const* original = before_present(chain, flags);
  if (original == nullptr) {
    return E_UNEXPECTED;
  }
  return after_present(
      reinterpret_cast<Present1Function>(original[kPresent1])(chain, interval, flags, parameters));
}

// A swap chain made by a copy: watched from now on.
void watch_chain(IDXGISwapChain1* chain, HWND window) {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  if (registry.chains.contains(chain)) {
    return;
  }
  auto state = std::make_unique<Chain>();
  state->window = window;
  state->original = private_table(registry, chain);
  void** table = *reinterpret_cast<void***>(chain);
  table[kPresent] = reinterpret_cast<void*>(&present);
  table[kPresent1] = reinterpret_cast<void*>(&present1);
  registry.chains.emplace(chain, std::move(state));
  ++registry.figures.swap_chains;
}

void* const* factory_original(const void* factory) {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  const auto found = registry.factories.find(factory);
  return found == registry.factories.end() ? nullptr : found->second;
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

// The copy's CreateDXGIFactory2: the real one, and the factory gets a private table.
HRESULT WINAPI create_factory2(UINT flags, REFIID interface_id, void** factory) {
  const HRESULT result = CreateDXGIFactory2(flags, interface_id, factory);
  if (result < 0 || factory == nullptr || *factory == nullptr) {
    return result;
  }
  ComPtr<IDXGIFactory2> second;
  if (static_cast<IUnknown*>(*factory)->QueryInterface(IID_IDXGIFactory2,
                                                       reinterpret_cast<void**>(second.GetAddressOf())) < 0) {
    return result;  // too old a factory to make these swap chains
  }
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  if (!registry.factories.contains(second.Get())) {
    void** original = private_table(registry, second.Get());
    void** table = *reinterpret_cast<void***>(second.Get());
    table[kCreateSwapChainForHwnd] = reinterpret_cast<void*>(&for_hwnd);
    table[kCreateSwapChainForComposition] = reinterpret_cast<void*>(&for_composition);
    registry.factories.emplace(second.Get(), original);
  }
  return result;
}

// Whether the copy is asking about a window it is to believe is on show: its hosted
// window (or a window inside it), or foobar2000's main window.
bool shown(Registry& registry, HWND window) FOC_REQUIRES(registry.mutex) {
  return window != nullptr && (sink_of(registry, window) != nullptr || window == registry.main_window ||
                               GetAncestor(window, GA_ROOT) == registry.main_window);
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

// NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-owning-memory)

}  // namespace

void watch_copy_graphics(HMODULE copy, HWND main_window) {
  {
    Registry& registry = Registry::instance();
    const MutexLock lock(registry.mutex);
    registry.main_window = main_window;
  }
  // The functions' addresses, as an import table holds them.
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
  const std::array<video::ImportRedirect, 4> redirects{
      video::ImportRedirect{.library = "USER32.dll",
                            .function = "IsIconic",
                            .replacement = reinterpret_cast<void*>(&is_iconic)},
      video::ImportRedirect{.library = "USER32.dll",
                            .function = "IsWindowVisible",
                            .replacement = reinterpret_cast<void*>(&is_window_visible)},
      video::ImportRedirect{.library = "dxgi.dll",
                            .function = "CreateDXGIFactory2",
                            .replacement = reinterpret_cast<void*>(&create_factory2)},
      video::ImportRedirect{.library = "dwmapi.dll",
                            .function = "DwmGetWindowAttribute",
                            .replacement = reinterpret_cast<void*>(&window_attribute)}};
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  (void)video::redirect_imports(copy, redirects);
}

void set_picture_sink(HWND window, std::uint32_t width, std::uint32_t height, PictureSink* sink) {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  if (sink == nullptr) {
    registry.sinks.erase(window);
  } else {
    registry.sinks.insert_or_assign(window, Sink{.width = width, .height = height, .sink = sink});
  }
}

GraphicsFigures graphics_figures() {
  Registry& registry = Registry::instance();
  const MutexLock lock(registry.mutex);
  return registry.figures;
}

}  // namespace foc
