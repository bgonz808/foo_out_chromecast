// foc_capture - captures one window and encodes it to H.264, to see what that costs
// and what it looks like, without foobar2000's help and without a Cast device.
//
//   foc_capture list                               visible windows that have a title
//   foc_capture <part of a window title> <out.mp4> [seconds] [fps] [kbit/s] [hw|sw] [gpu]
//
// `gpu` is a graphics card's number from `list`; without it Windows' default is used.
//
// The window is read with Windows.Graphics.Capture (frames arrive as textures on
// the graphics card), copied there into the encoder's own textures, and encoded by
// Media Foundation - on the graphics card too, unless `sw` asks for the software
// encoder. Nothing is copied to main memory on the way.
#include <Windows.h>

#include <Mferror.h>
#include <codecapi.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <Windows.Graphics.Capture.Interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/windows.foundation.h>
#include <winrt/windows.graphics.capture.h>
#include <winrt/windows.graphics.directx.direct3d11.h>
#include <winrt/windows.graphics.directx.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <iostream>
#include <iterator>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace {

using winrt::check_hresult;
using winrt::com_ptr;
using winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame;
using winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool;
using winrt::Windows::Graphics::Capture::GraphicsCaptureItem;
using winrt::Windows::Graphics::Capture::GraphicsCaptureSession;
using winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;

// Media Foundation counts time in units of 100 ns.
constexpr std::int64_t kTicksPerSecond = 10'000'000;
constexpr std::int64_t kNanosecondsPerSecond = 1'000'000'000;
constexpr std::uint32_t kBitsPerKilobit = 1000;
constexpr std::uint32_t kKeyframeSeconds = 2;
constexpr std::size_t kTitleLength = 256;

struct Options {
  std::wstring title;
  std::wstring file;
  std::uint32_t seconds = 10;
  std::uint32_t fps = 60;
  std::uint32_t kbps = 8000;
  bool hardware = true;
  std::optional<std::uint32_t> adapter;  // which graphics card; none = Windows' default
};

std::string narrow(std::wstring_view text) {
  const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
                                         nullptr, nullptr);
  std::string result(static_cast<std::size_t>(std::max(length, 0)), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length, nullptr,
                      nullptr);
  return result;
}

std::uint32_t parse_or(std::wstring_view text, std::uint32_t fallback) {
  constexpr std::uint32_t kTen = 10;
  constexpr std::size_t kMostDigits = 9;
  if (text.empty() || text.size() > kMostDigits) {
    return fallback;
  }
  std::uint32_t value = 0;
  for (const wchar_t digit : text) {
    if (digit < L'0' || digit > L'9') {
      return fallback;
    }
    value = (value * kTen) + static_cast<std::uint32_t>(digit - L'0');
  }
  return value;
}

std::wstring title_of(HWND window) {
  std::array<wchar_t, kTitleLength> title{};
  const int length = GetWindowTextW(window, title.data(), static_cast<int>(title.size()));
  return {title.data(), static_cast<std::size_t>(std::max(length, 0))};
}

// The first visible top-level window whose title contains `part`.
HWND find_window(std::wstring_view part) {
  for (HWND window = GetTopWindow(nullptr); window != nullptr; window = GetWindow(window, GW_HWNDNEXT)) {
    if (IsWindowVisible(window) != 0 && IsIconic(window) == 0 &&
        title_of(window).find(part) != std::wstring::npos) {
      return window;
    }
  }
  return nullptr;
}

// The graphics cards Windows knows, in its order.
com_ptr<IDXGIAdapter1> adapter_at(std::uint32_t index) {
  com_ptr<IDXGIFactory1> factory;
  check_hresult(CreateDXGIFactory1(winrt::guid_of<IDXGIFactory1>(), factory.put_void()));
  com_ptr<IDXGIAdapter1> adapter;
  if (factory->EnumAdapters1(index, adapter.put()) < 0) {
    return nullptr;
  }
  return adapter;
}

std::string name_of(IDXGIAdapter1& adapter) {
  DXGI_ADAPTER_DESC1 description{};
  check_hresult(adapter.GetDesc1(&description));
  return narrow(std::wstring_view(std::data(description.Description)));
}

int list_windows() {
  for (std::uint32_t index = 0; const com_ptr<IDXGIAdapter1> adapter = adapter_at(index); ++index) {
    std::cout << "graphics card " << index << ": " << name_of(*adapter) << '\n';
  }
  for (HWND window = GetTopWindow(nullptr); window != nullptr; window = GetWindow(window, GW_HWNDNEXT)) {
    const std::wstring title = title_of(window);
    if (IsWindowVisible(window) == 0 || title.empty()) {
      continue;
    }
    RECT area{};
    GetClientRect(window, &area);
    std::cout << (area.right - area.left) << "x" << (area.bottom - area.top)
              << (IsIconic(window) != 0 ? " (minimised) " : " ") << narrow(title) << '\n';
  }
  return 0;
}

// The graphics card, shared by the capture and the encoder.
struct Graphics {
  com_ptr<ID3D11Device> device;
  com_ptr<ID3D11DeviceContext> context;
  IDirect3DDevice winrt_device{nullptr};
  com_ptr<IMFDXGIDeviceManager> manager;
};

Graphics open_graphics(std::optional<std::uint32_t> chosen) {
  Graphics graphics;
  const com_ptr<IDXGIAdapter1> adapter = chosen ? adapter_at(*chosen) : nullptr;
  if (chosen && !adapter) {
    throw std::runtime_error("there is no graphics card with that number");
  }
  // A named card must be opened with the driver type left open.
  check_hresult(D3D11CreateDevice(
      adapter.get(), adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
      static_cast<UINT>(D3D11_CREATE_DEVICE_BGRA_SUPPORT) |
          static_cast<UINT>(D3D11_CREATE_DEVICE_VIDEO_SUPPORT),
      nullptr, 0, D3D11_SDK_VERSION, graphics.device.put(), nullptr, graphics.context.put()));
  com_ptr<IDXGIAdapter> used;
  check_hresult(graphics.device.as<IDXGIDevice>()->GetAdapter(used.put()));
  std::cout << "graphics card: " << name_of(*used.as<IDXGIAdapter1>()) << '\n';
  // Media Foundation's threads use the device as well.
  graphics.device.as<ID3D11Multithread>()->SetMultithreadProtected(TRUE);
  com_ptr<::IInspectable> inspectable;
  check_hresult(
      CreateDirect3D11DeviceFromDXGIDevice(graphics.device.as<IDXGIDevice>().get(), inspectable.put()));
  graphics.winrt_device = inspectable.as<IDirect3DDevice>();
  UINT token = 0;
  check_hresult(MFCreateDXGIDeviceManager(&token, graphics.manager.put()));
  check_hresult(graphics.manager->ResetDevice(graphics.device.get(), token));
  return graphics;
}

struct PictureSize {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
};

com_ptr<IMFMediaType> picture_type(const GUID& format, PictureSize size, std::uint32_t fps) {
  com_ptr<IMFMediaType> type;
  check_hresult(MFCreateMediaType(type.put()));
  check_hresult(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
  check_hresult(type->SetGUID(MF_MT_SUBTYPE, format));
  check_hresult(type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
  check_hresult(MFSetAttributeSize(type.get(), MF_MT_FRAME_SIZE, size.width, size.height));
  check_hresult(MFSetAttributeRatio(type.get(), MF_MT_FRAME_RATE, fps, 1));
  check_hresult(MFSetAttributeRatio(type.get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
  return type;
}

// The encoder, writing fragmented MP4, and the pool of textures it takes frames in.
struct Encoder {
  com_ptr<IMFSinkWriter> writer;
  com_ptr<IMFVideoSampleAllocatorEx> pool;
  DWORD stream = 0;
};

Encoder open_encoder(const Options& options, const Graphics& graphics, PictureSize size) {
  constexpr DWORD kPoolStart = 2;
  constexpr DWORD kPoolLimit = 16;
  com_ptr<IMFAttributes> settings;
  check_hresult(MFCreateAttributes(settings.put(), 4));
  check_hresult(settings->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_FMPEG4));
  check_hresult(settings->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, options.hardware ? 1U : 0U));
  check_hresult(settings->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, 1U));
  check_hresult(settings->SetUnknown(MF_SINK_WRITER_D3D_MANAGER, graphics.manager.get()));

  Encoder encoder;
  check_hresult(
      MFCreateSinkWriterFromURL(options.file.c_str(), nullptr, settings.get(), encoder.writer.put()));
  const com_ptr<IMFMediaType> encoded = picture_type(MFVideoFormat_H264, size, options.fps);
  check_hresult(encoded->SetUINT32(MF_MT_AVG_BITRATE, options.kbps * kBitsPerKilobit));
  check_hresult(encoded->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High));
  check_hresult(encoded->SetUINT32(MF_MT_MAX_KEYFRAME_SPACING, options.fps * kKeyframeSeconds));
  check_hresult(encoder.writer->AddStream(encoded.get(), &encoder.stream));
  const com_ptr<IMFMediaType> raw = picture_type(MFVideoFormat_ARGB32, size, options.fps);
  check_hresult(encoder.writer->SetInputMediaType(encoder.stream, raw.get(), nullptr));
  check_hresult(encoder.writer->BeginWriting());

  check_hresult(
      MFCreateVideoSampleAllocatorEx(winrt::guid_of<IMFVideoSampleAllocatorEx>(), encoder.pool.put_void()));
  check_hresult(encoder.pool->SetDirectXManager(graphics.manager.get()));
  com_ptr<IMFAttributes> textures;
  check_hresult(MFCreateAttributes(textures.put(), 1));
  check_hresult(textures->SetUINT32(
      MF_SA_D3D11_BINDFLAGS,
      static_cast<UINT>(D3D11_BIND_RENDER_TARGET) | static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE)));
  check_hresult(encoder.pool->InitializeSampleAllocatorEx(kPoolStart, kPoolLimit, textures.get(), raw.get()));
  return encoder;
}

com_ptr<ID3D11Texture2D> texture_of(const Direct3D11CaptureFrame& frame) {
  const auto access =
      frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
  com_ptr<ID3D11Texture2D> texture;
  check_hresult(access->GetInterface(winrt::guid_of<ID3D11Texture2D>(), texture.put_void()));
  return texture;
}

// Copies the captured picture into one of the encoder's textures and hands it over.
// False if the encoder has not given any texture back yet (it is behind).
bool encode(const Encoder& encoder, ID3D11DeviceContext& context, ID3D11Texture2D& picture, PictureSize size,
            std::int64_t time, std::int64_t duration) {
  com_ptr<IMFSample> sample;
  const HRESULT allocated = encoder.pool->AllocateSample(sample.put());
  if (allocated == MF_E_SAMPLEALLOCATOR_EMPTY) {
    return false;
  }
  check_hresult(allocated);
  com_ptr<IMFMediaBuffer> buffer;
  check_hresult(sample->GetBufferByIndex(0, buffer.put()));
  const com_ptr<IMFDXGIBuffer> surface = buffer.as<IMFDXGIBuffer>();
  com_ptr<ID3D11Texture2D> target;
  check_hresult(surface->GetResource(winrt::guid_of<ID3D11Texture2D>(), target.put_void()));
  UINT index = 0;
  check_hresult(surface->GetSubresourceIndex(&index));
  const D3D11_BOX box{.left = 0, .top = 0, .front = 0, .right = size.width, .bottom = size.height, .back = 1};
  context.CopySubresourceRegion(target.get(), index, 0, 0, 0, &picture, 0, &box);
  DWORD length = 0;
  check_hresult(buffer->GetMaxLength(&length));
  check_hresult(buffer->SetCurrentLength(length));
  check_hresult(sample->SetSampleTime(time));
  check_hresult(sample->SetSampleDuration(duration));
  check_hresult(encoder.writer->WriteSample(encoder.stream, sample.get()));
  return true;
}

// Processor time this process has used so far, in 100 ns units.
std::uint64_t processor_time() {
  constexpr unsigned kHighShift = 32;
  FILETIME created{};
  FILETIME exited{};
  FILETIME kernel{};
  FILETIME user{};
  GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
  const auto ticks = [](const FILETIME& time) {
    return (std::uint64_t{time.dwHighDateTime} << kHighShift) | time.dwLowDateTime;
  };
  return ticks(kernel) + ticks(user);
}

struct Tally {
  std::uint32_t fresh = 0;     // the window had drawn something new
  std::uint32_t repeated = 0;  // it had not: the previous picture again
  std::uint32_t waiting = 0;   // nothing captured yet
  std::uint32_t behind = 0;    // the encoder had no free texture
};

int capture(const Options& options) {
  HWND window =
      find_window(options.title);  // NOLINT(misc-const-correctness): a const HWND is a misplaced const
  if (window == nullptr) {
    std::cout << "error: no visible window has \"" << narrow(options.title) << "\" in its title\n";
    return 1;
  }
  std::cout << "window: " << narrow(title_of(window)) << '\n';
  const Graphics graphics = open_graphics(options.adapter);

  const auto factory = winrt::get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
  GraphicsCaptureItem item{nullptr};
  check_hresult(
      factory->CreateForWindow(window, winrt::guid_of<GraphicsCaptureItem>(), winrt::put_abi(item)));
  const winrt::Windows::Graphics::SizeInt32 source = item.Size();
  // H.264 wants even dimensions: an odd last row or column is left out.
  const PictureSize size{.width = static_cast<std::uint32_t>(source.Width) & ~1U,
                         .height = static_cast<std::uint32_t>(source.Height) & ~1U};
  if (size.width == 0 || size.height == 0) {
    std::cout << "error: the window has no area\n";
    return 1;
  }
  std::cout << "picture: " << size.width << "x" << size.height << " at " << options.fps << " fps, "
            << options.kbps << " kbit/s, " << (options.hardware ? "hardware" : "software") << " encoder, "
            << options.seconds << " s\n";

  const Direct3D11CaptureFramePool frames = Direct3D11CaptureFramePool::CreateFreeThreaded(
      graphics.winrt_device, winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2,
      source);
  const GraphicsCaptureSession session = frames.CreateCaptureSession(item);
  session.IsCursorCaptureEnabled(false);
  try {
    session.IsBorderRequired(false);
  } catch (const winrt::hresult_error&) {
    std::cout << "note: this Windows draws a border around the captured window\n";
  }
  const Encoder encoder = open_encoder(options, graphics, size);
  session.StartCapture();

  Tally tally;
  Direct3D11CaptureFrame held{nullptr};
  const std::int64_t duration = kTicksPerSecond / options.fps;
  const std::uint32_t total = options.fps * options.seconds;
  const std::uint64_t processor_before = processor_time();
  const auto started = std::chrono::steady_clock::now();
  for (std::uint32_t index = 0; index < total; ++index) {
    std::this_thread::sleep_until(
        started + std::chrono::nanoseconds((std::int64_t{index} * kNanosecondsPerSecond) / options.fps));
    bool fresh = false;
    for (Direct3D11CaptureFrame next = frames.TryGetNextFrame(); next != nullptr;
         next = frames.TryGetNextFrame()) {
      if (held != nullptr) {
        held.Close();
      }
      held = next;
      fresh = true;
    }
    if (held == nullptr) {
      ++tally.waiting;
      continue;
    }
    const winrt::Windows::Graphics::SizeInt32 now = held.ContentSize();
    if (now.Width != source.Width || now.Height != source.Height) {
      std::cout << "the window changed size; stopping\n";
      break;
    }
    const com_ptr<ID3D11Texture2D> picture = texture_of(held);
    if (!encode(encoder, *graphics.context, *picture, size,
                (std::int64_t{index} * kTicksPerSecond) / options.fps, duration)) {
      ++tally.behind;
    } else if (fresh) {
      ++tally.fresh;
    } else {
      ++tally.repeated;
    }
  }
  const std::chrono::duration<double> wall = std::chrono::steady_clock::now() - started;
  const std::uint64_t processor_used = processor_time() - processor_before;
  session.Close();
  check_hresult(encoder.writer->Finalize());

  constexpr double kPercent = 100.0;
  std::cout << "frames: " << tally.fresh << " new, " << tally.repeated
            << " repeated (window had not redrawn), " << tally.behind << " skipped (encoder behind), "
            << tally.waiting << " before the first picture\n";
  std::cout << "this process, capture and encoding together: "
            << (static_cast<double>(processor_used) / static_cast<double>(kTicksPerSecond)) / wall.count() *
                   kPercent
            << "% of one core over " << wall.count() << " s\n";
  return 0;
}

int run(std::span<wchar_t*> arguments) {
  constexpr std::size_t kSeconds = 3;
  constexpr std::size_t kFps = 4;
  constexpr std::size_t kKbps = 5;
  constexpr std::size_t kEncoder = 6;
  constexpr std::size_t kAdapter = 7;
  if (arguments.size() == 2 && std::wstring_view(arguments[1]) == L"list") {
    return list_windows();
  }
  if (arguments.size() < 3) {
    std::cout
        << "usage:\n  foc_capture list\n  foc_capture <part of a window title> <out.mp4> [seconds] [fps] "
           "[kbit/s] [hw|sw] [gpu]\n";
    return 2;
  }
  Options options;
  options.title = arguments[1];
  options.file = arguments[2];
  options.seconds =
      arguments.size() > kSeconds ? parse_or(arguments[kSeconds], options.seconds) : options.seconds;
  options.fps = arguments.size() > kFps ? std::max(parse_or(arguments[kFps], options.fps), 1U) : options.fps;
  options.kbps = arguments.size() > kKbps ? parse_or(arguments[kKbps], options.kbps) : options.kbps;
  options.hardware = arguments.size() <= kEncoder || std::wstring_view(arguments[kEncoder]) != L"sw";

  if (arguments.size() > kAdapter) {
    options.adapter = parse_or(arguments[kAdapter], 0);
  }

  winrt::init_apartment(winrt::apartment_type::multi_threaded);
  check_hresult(MFStartup(MF_VERSION));
  const int result = capture(options);
  MFShutdown();
  return result;
}

}  // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): the program's entry point
int wmain(int argc, wchar_t** argv) {
  try {
    return run(std::span<wchar_t*>(argv, static_cast<std::size_t>(argc)));
  } catch (const winrt::hresult_error& error) {
    std::cout << "error: " << narrow(error.message()) << " (0x" << std::hex
              << static_cast<std::uint32_t>(error.code().value) << ")\n";
  } catch (const std::exception& error) {
    std::cout << "error: " << error.what() << '\n';
  }
  return 1;
}
