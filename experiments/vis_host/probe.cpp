// EXPERIMENT - not part of the plugin, not built by default, not released.
//
// Can a visualiser be run a second time inside one foobar2000, fed our audio and our
// clock, on a thread of our own? A component reaches foobar2000 only through the
// interface (foobar2000_api) its host hands it when loading it. This probe loads a
// private second copy of a visualiser's DLL (a temporary file, loaded by Windows as
// usual; the installed DLL is only read) and is that copy's host: every request is
// passed to the real foobar2000 except the one for the visualisation service, which
// gets ours.
//
// Driven by environment variables, so that it does nothing unless asked:
//   FOC_VIS_DLL      the visualiser component to copy and load
//   FOC_VIS_LOG      where to write what happened
//   FOC_VIS_SECONDS  how long to keep the window (default 15)
#include <SDK/foobar2000.h>

#include <SDK/component.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <wingdi.h>

#include <psapi.h>

#include <dwmapi.h>

#include <codecapi.h>
#include <d2d1.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_3.h>
#include <gl/GL.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <strmif.h>

namespace {

std::mutex g_log_mutex;
FILE* g_log = nullptr;

void note(const char* format, ...) {
  const std::lock_guard<std::mutex> lock(g_log_mutex);
  if (g_log == nullptr) {
    return;
  }
  va_list arguments;
  va_start(arguments, format);
  std::vfprintf(g_log, format, arguments);
  va_end(arguments);
  std::fputc('\n', g_log);
  std::fflush(g_log);
}

std::string text_of(const GUID& guid) {
  return pfc::print_guid(guid).get_ptr();
}

std::vector<short> g_pcm;  // the audio the copy is fed, if a file was given
const double kPi = 3.14159265358979323846;
const unsigned kRate = 44100;
const auto g_started = std::chrono::steady_clock::now();
std::atomic<unsigned> g_time_calls{0};
std::atomic<unsigned> g_chunk_calls{0};
std::atomic<unsigned> g_spectrum_calls{0};
std::atomic<unsigned long> g_stream_thread{0};

// The clock the copy sees. Real time for now; the point of the experiment is that
// it is ours to set.
double g_speed = 1.0;
// Step mode: time stands still except when the host moves it on by one frame.
std::atomic<bool> g_step_mode{false};
std::atomic<double> g_virtual_time{0.0};  // music time: what the copy is told is playing
// Pacing time: what its high-resolution and wall clocks show. It only decides WHEN the
// copy draws, so it may run ahead freely; the music time alone decides WHAT it draws.
std::atomic<double> g_pace_time{0.0};
std::atomic<unsigned> g_pace_nudges{0};
double clock_now() {
  if (g_step_mode) {
    return g_virtual_time.load();
  }
  return g_speed * std::chrono::duration<double>(std::chrono::steady_clock::now() - g_started).count();
}

void run_queued_callbacks();

// The call stack of another thread, as module+offset, written to the log.
void note_stack_of(DWORD thread_id, const char* why) {
  const HANDLE thread =
      OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, thread_id);
  if (thread == nullptr) {
    note("STACK (%s): cannot open thread %lu", why, thread_id);
    return;
  }
  SuspendThread(thread);
  CONTEXT context = {};
  context.ContextFlags = CONTEXT_FULL;
  std::string text;
  if (GetThreadContext(thread, &context) != 0) {
    for (int depth = 0; depth < 24 && context.Rip != 0; ++depth) {
      HMODULE module = nullptr;
      char name[MAX_PATH] = "?";
      if (GetModuleHandleExA(
              GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
              reinterpret_cast<LPCSTR>(context.Rip), &module) != 0 &&
          module != nullptr) {
        GetModuleFileNameA(module, name, MAX_PATH);
      }
      const char* base = std::strrchr(name, '\\');
      char line[400];
      std::snprintf(line, sizeof(line), "\n      %s+0x%llX", base != nullptr ? base + 1 : name,
                    static_cast<unsigned long long>(context.Rip - reinterpret_cast<DWORD64>(module)));
      text += line;
      DWORD64 image = 0;
      UNWIND_HISTORY_TABLE history = {};
      PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &image, &history);
      if (function == nullptr) {
        context.Rip = *reinterpret_cast<DWORD64*>(context.Rsp);  // a leaf: the return address is on top
        context.Rsp += 8;
      } else {
        void* handler = nullptr;
        DWORD64 frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, function, &context, &handler, &frame,
                         nullptr);
      }
    }
  }
  ResumeThread(thread);
  CloseHandle(thread);
  note("STACK (%s), thread %lu:%s", why, thread_id, text.c_str());
}
std::atomic<unsigned> g_callbacks_run{0};

// ---- the copy's timers, taken over ------------------------------------------------
// The copy's calls to these Windows functions are redirected to us by rewriting the
// copy's own import table in memory (only the copy's; nothing on disk, nothing of
// foobar2000's). In step mode no real timer exists: the host fires them.
struct TimerRecord {
  HWND window;
  UINT_PTR id;
  UINT interval;
  TIMERPROC procedure;
};
std::mutex g_timer_mutex;
std::vector<TimerRecord> g_timers;
std::atomic<unsigned> g_invalidations{0};
std::atomic<unsigned> g_swaps{0};
std::atomic<unsigned> g_counter_reads{0};
std::atomic<unsigned> g_queue_timers{0};

UINT_PTR WINAPI hooked_set_timer(HWND window, UINT_PTR id, UINT interval, TIMERPROC procedure) {
  note("SetTimer(window %p, id %llu, every %u ms, %s) on thread %lu", static_cast<void*>(window),
       static_cast<unsigned long long>(id), interval, procedure != nullptr ? "callback" : "WM_TIMER",
       GetCurrentThreadId());
  if (!g_step_mode) {
    return SetTimer(window, id, interval, procedure);
  }
  const std::lock_guard<std::mutex> lock(g_timer_mutex);
  static UINT_PTR invented = 0x7000;
  if (id == 0) {
    id = ++invented;
  }
  for (TimerRecord& timer : g_timers) {
    if (timer.window == window && timer.id == id) {
      timer.interval = interval;
      timer.procedure = procedure;
      return id;
    }
  }
  g_timers.push_back(TimerRecord{window, id, interval, procedure});
  return id;
}

BOOL WINAPI hooked_kill_timer(HWND window, UINT_PTR id) {
  if (!g_step_mode) {
    return KillTimer(window, id);
  }
  const std::lock_guard<std::mutex> lock(g_timer_mutex);
  std::erase_if(g_timers, [&](const TimerRecord& timer) { return timer.window == window && timer.id == id; });
  return TRUE;
}

BOOL WINAPI hooked_invalidate(HWND window, const RECT* area, BOOL erase) {
  ++g_invalidations;
  return InvalidateRect(window, area, erase);
}

std::atomic<unsigned> g_swap_distinct{0};
std::atomic<long long> g_swap_read_microseconds{0};
unsigned g_swap_previous = 0;
std::string g_swap_save;
void save_picture(const std::string& file, int width, int height, const std::vector<unsigned>& pixels);

// An OpenGL visualiser finishes each frame with SwapBuffers: the picture is complete
// and still in the back buffer. In step mode we read it there and do not swap, so
// the display's refresh does not pace the copy; and each finished frame moves the
// clock on by one frame, however many the copy chooses to draw per step.
BOOL WINAPI hooked_swap(HDC context) {
  const unsigned number = ++g_swaps;
  if (!g_step_mode) {
    return SwapBuffers(context);
  }
  const auto started = std::chrono::steady_clock::now();
  RECT area = {};
  GetClientRect(WindowFromDC(context), &area);
  static std::vector<unsigned> pixels;
  static const bool count_only = std::getenv("FOC_VIS_NOFRAME") != nullptr;
  pixels.resize(count_only ? 0 : static_cast<size_t>(area.right) * static_cast<size_t>(area.bottom));
  if (!pixels.empty()) {
    constexpr GLenum kBgra = 0x80E1;
    glReadPixels(0, 0, area.right, area.bottom, kBgra, GL_UNSIGNED_BYTE, pixels.data());
    unsigned sum = 0;
    for (size_t index = 0; index < pixels.size(); index += 7) {
      sum = sum * 31 + pixels[index];
    }
    if (sum != g_swap_previous) {
      g_swap_previous = sum;
      ++g_swap_distinct;
    }
    if (number == 91 && !g_swap_save.empty()) {
      std::vector<unsigned> upright(pixels.size());  // OpenGL's rows run bottom to top
      for (LONG row = 0; row < area.bottom; ++row) {
        std::memcpy(&upright[static_cast<size_t>(row) * area.right],
                    &pixels[static_cast<size_t>(area.bottom - 1 - row) * area.right],
                    static_cast<size_t>(area.right) * sizeof(unsigned));
      }
      save_picture(g_swap_save, area.right, area.bottom, upright);
    }
  }
  g_swap_read_microseconds +=
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started)
          .count();
  g_virtual_time.store(static_cast<double>(number) / 60.0);
  g_pace_time.store(static_cast<double>(number) / 60.0);
  return TRUE;
}

// The wall clock, for a copy that paces itself by it.
std::atomic<unsigned> g_wall_reads{0};
void WINAPI hooked_wall_clock(LPFILETIME value) {
  ++g_wall_reads;
  GetSystemTimeAsFileTime(value);
  if (g_step_mode && value != nullptr) {
    static const FILETIME base = *value;
    ULARGE_INTEGER ticks;
    ticks.LowPart = base.dwLowDateTime;
    ticks.HighPart = base.dwHighDateTime;
    ticks.QuadPart += static_cast<ULONGLONG>(g_pace_time.load() * 10'000'000.0);
    value->dwLowDateTime = ticks.LowPart;
    value->dwHighDateTime = ticks.HighPart;
  }
}

// The high-resolution clock as the copy sees it. In step mode it shows our frame
// time, so a drawing thread that asks "is it time for the next frame?" gets our
// answer.
long long virtual_counter() {
  static const long long frequency = [] {
    LARGE_INTEGER value;
    QueryPerformanceFrequency(&value);
    return value.QuadPart;
  }();
  static const long long base = [] {
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    return value.QuadPart;
  }();
  return base + static_cast<long long>(g_pace_time.load() * static_cast<double>(frequency));
}

BOOL WINAPI hooked_counter(LARGE_INTEGER* value) {
  ++g_counter_reads;
  if (g_step_mode && value != nullptr) {
    value->QuadPart = virtual_counter();
    return TRUE;
  }
  return QueryPerformanceCounter(value);
}

long long __cdecl hooked_library_counter() {
  ++g_counter_reads;
  if (g_step_mode) {
    return virtual_counter();
  }
  LARGE_INTEGER value;
  QueryPerformanceCounter(&value);
  return value.QuadPart;
}

// Released once per frame by the host; a drawing thread's short pacing wait sits on
// it instead of on the real clock.
HANDLE g_step_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
std::atomic<unsigned> g_gated_waits{0};

// One-shot timers the copy asked for (projectM re-arms one every 10 ms as its frame
// pacer). In step mode none really exists: the host calls them, once each, per frame.
struct QueueTimer {
  WAITORTIMERCALLBACK callback;
  PVOID parameter;
};
std::vector<QueueTimer> g_queue_pending;

BOOL WINAPI hooked_queue_timer(PHANDLE timer, HANDLE queue, WAITORTIMERCALLBACK callback, PVOID parameter,
                               DWORD due, DWORD period, ULONG flags) {
  if (g_queue_timers.fetch_add(1) < 3) {
    note("CreateTimerQueueTimer(due %lu ms, period %lu ms) on thread %lu", due, period, GetCurrentThreadId());
  }
  if (!g_step_mode) {
    return CreateTimerQueueTimer(timer, queue, callback, parameter, due, period, flags);
  }
  static char invented_handles[1 << 16];
  static std::atomic<unsigned> next{0};
  const std::lock_guard<std::mutex> lock(g_timer_mutex);
  g_queue_pending.push_back(QueueTimer{callback, parameter});
  if (timer != nullptr) {
    *timer = &invented_handles[next.fetch_add(1) % sizeof(invented_handles)];
  }
  return TRUE;
}

// How the copy's threads wait: a drawing thread that paces itself shows up here as
// many waits with a short timeout.
struct WaitTally {
  std::atomic<unsigned> endless{0};
  std::atomic<unsigned> timed{0};
  std::atomic<unsigned long> last_timeout{0};
  std::atomic<unsigned long> last_thread{0};
};
WaitTally g_wait_object;
WaitTally g_wait_condition;
WaitTally g_wait_library;
std::atomic<unsigned> g_presents_withheld{0};
std::atomic<unsigned> g_present_ok{0};
std::atomic<unsigned> g_present_occluded{0};
std::atomic<unsigned> g_present_other{0};
std::atomic<unsigned> g_present_tests{0};
std::atomic<long long> g_record_wait_microseconds{0};
const bool g_hide_occlusion = std::getenv("FOC_VIS_SHOWOCCLUSION") == nullptr;
// Windows answers a Present with "occluded" when the window is covered or hidden, and
// a considerate visualiser then slows itself to a crawl. Ours is hidden on purpose.
HRESULT seen_by_copy(HRESULT real, UINT flags) {
  constexpr UINT kTestOnly = 0x1;  // DXGI_PRESENT_TEST
  if ((flags & kTestOnly) != 0) {
    ++g_present_tests;
  }
  if (real == DXGI_STATUS_OCCLUDED) {
    ++g_present_occluded;
    return g_hide_occlusion ? S_OK : real;
  }
  if (real == S_OK) {
    ++g_present_ok;
  } else {
    ++g_present_other;
  }
  return real;
}
const bool g_withhold = std::getenv("FOC_VIS_WITHHOLD") != nullptr;
const bool g_say_visible = std::getenv("FOC_VIS_SAYVISIBLE") != nullptr;
const bool g_say_uncloaked = std::getenv("FOC_VIS_SAYUNCLOAKED") != nullptr;
const bool g_tune = std::getenv("FOC_VIS_NOTUNE") == nullptr;
std::atomic<bool> g_gate_waits{false};

void tally(WaitTally& into, DWORD timeout) {
  if (timeout == INFINITE) {
    ++into.endless;
  } else {
    ++into.timed;
    into.last_timeout = timeout;
    into.last_thread = GetCurrentThreadId();
  }
}

DWORD WINAPI hooked_wait_object(HANDLE handle, DWORD timeout) {
  tally(g_wait_object, timeout);
  if (g_step_mode && g_gate_waits && timeout != INFINITE && timeout != 0) {
    // "Wait for this, or until the pacing time has passed": the time passes when the
    // host says so. What it was really waiting for still wakes it.
    ++g_gated_waits;
    const HANDLE both[2] = {handle, g_step_event};
    const DWORD woke = WaitForMultipleObjects(2, both, FALSE, 2000);
    // Once we withhold the copy's presents, what it waits on here ("the swap chain is
    // ready for another frame") would never come true: the host's release stands in
    // for it.
    if (woke == WAIT_OBJECT_0 + 1 && g_presents_withheld.load() > 0) {
      return WAIT_OBJECT_0;
    }
    return woke == WAIT_OBJECT_0 ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
  }
  return WaitForSingleObject(handle, timeout);
}

BOOL WINAPI hooked_sleep_condition(PCONDITION_VARIABLE condition, PSRWLOCK lock, DWORD timeout, ULONG flags) {
  tally(g_wait_condition, timeout);
  return SleepConditionVariableSRW(condition, lock, timeout, flags);
}

WaitTally g_wait_many;
DWORD WINAPI hooked_wait_many(DWORD count, const HANDLE* handles, BOOL all, DWORD timeout) {
  tally(g_wait_many, timeout);
  return WaitForMultipleObjects(count, handles, all, timeout);
}

void note_waits(const char* name, const WaitTally& from) {
  note("  %s: %u endless waits, %u timed waits (last timeout %lu ms, on thread %lu)", name,
       from.endless.load(), from.timed.load(), from.last_timeout.load(), from.last_thread.load());
}

HWND WINAPI hooked_create_window(DWORD extended, LPCWSTR class_name, LPCWSTR title, DWORD style, int x, int y,
                                 int width, int height, HWND parent, HMENU menu, HINSTANCE instance,
                                 LPVOID parameter) {
  const HWND window = CreateWindowExW(extended, class_name, title, style, x, y, width, height, parent, menu,
                                      instance, parameter);
  const DWORD error = GetLastError();
  const bool is_atom = (reinterpret_cast<ULONG_PTR>(class_name) >> 16) == 0;
  const std::string name = is_atom ? "atom " + std::to_string(reinterpret_cast<ULONG_PTR>(class_name))
                                   : std::string(pfc::stringcvt::string_utf8_from_wide(class_name).get_ptr());
  note("CreateWindowEx(class \"%s\", module %p) -> %p%s", name.c_str(), static_cast<void*>(instance),
       static_cast<void*>(window),
       window == nullptr ? ("  FAILED, error " + std::to_string(error)).c_str() : "");
  SetLastError(error);
  return window;
}

ATOM WINAPI hooked_register_class(const WNDCLASSEXW* description) {
  const ATOM atom = RegisterClassExW(description);
  const DWORD error = GetLastError();
  note("RegisterClassEx(module %p) -> atom %u%s", static_cast<void*>(description->hInstance),
       static_cast<unsigned>(atom), atom == 0 ? ("  FAILED, error " + std::to_string(error)).c_str() : "");
  SetLastError(error);
  return atom;
}

ATOM WINAPI hooked_register_class_old(const WNDCLASSW* description) {
  const ATOM atom = RegisterClassW(description);
  note("RegisterClass(module %p) -> atom %u", static_cast<void*>(description->hInstance),
       static_cast<unsigned>(atom));
  return atom;
}

// ---- the copy's own graphics, watched ------------------------------------------------
// A visualiser that draws with Direct3D finishes each frame by calling Present on
// its swap chain. That is the exact moment its picture is complete, and the picture
// is right there, on the graphics card. To see that call, the swap chain object the
// copy is given gets a private table of functions (a copy of the real one with two
// entries replaced). Only that one object is changed; nothing in Windows' own code
// or tables is.
void save_picture(const std::string& file, int width, int height, const std::vector<unsigned>& pixels);
void** g_factory_table = nullptr;
void** g_chain_table = nullptr;
std::atomic<unsigned> g_presents{0};
std::atomic<unsigned> g_present_distinct{0};
std::atomic<long long> g_present_read_microseconds{0};
unsigned g_present_previous = 0;
std::string g_present_save;

void** private_table(void* object, void**& original) {
  constexpr size_t kEntries = 64;
  auto** slot = static_cast<void***>(object);
  original = *slot;
  auto** table = new void*[kEntries];
  std::memcpy(table, original, kEntries * sizeof(void*));
  *slot = table;
  return table;
}

// ---- connected: the copy's finished frames into the hardware encoder ------------------
// Each presented frame is copied, on the graphics card, into one of the encoder's
// textures and written with the time of the music it shows; the audio for that
// 1/60 s goes in beside it. The result is an MP4 in which picture and sound were
// produced together, offline.
struct Recorder {
  IMFSinkWriter* writer = nullptr;
  IMFVideoSampleAllocatorEx* pool = nullptr;
  DWORD video = 0;
  DWORD audio = 0;
  unsigned frames = 0;
  UINT width = 0;
  UINT height = 0;
  bool failed = false;
};
Recorder g_recorder;
std::atomic<long long> g_us_pool{0};   // waiting for the encoder to hand a texture back
std::atomic<long long> g_us_copy{0};   // copying the frame on the graphics card
std::atomic<long long> g_us_write{0};  // handing video and sound to the writer
std::atomic<unsigned> g_pool_waits{0};
std::atomic<long long> g_us_host_wait{0};  // the host waiting for the copy to present
std::atomic<unsigned> g_host_gave_up{0};
std::atomic<unsigned> g_messages_while_waiting{0};
std::mutex g_recorder_mutex;  // a frame is never written while the file is being closed
std::atomic<bool> g_recording_complete{false};
std::wstring g_record_file;
constexpr LONGLONG kTicks = 10'000'000;
constexpr unsigned kFps = 60;

bool check(HRESULT result, const char* step) {
  if (FAILED(result)) {
    note("RECORDER: %s failed (0x%08lX)", step, static_cast<unsigned long>(result));
    g_recorder.failed = true;
    return false;
  }
  return true;
}

IMFMediaType* picture_type(const GUID& format, UINT width, UINT height) {
  IMFMediaType* type = nullptr;
  MFCreateMediaType(&type);
  type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  type->SetGUID(MF_MT_SUBTYPE, format);
  type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  MFSetAttributeSize(type, MF_MT_FRAME_SIZE, width, height);
  MFSetAttributeRatio(type, MF_MT_FRAME_RATE, kFps, 1);
  MFSetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  return type;
}

void start_recording(ID3D11Device* device, UINT width, UINT height) {
  g_recorder.width = width & ~1U;
  g_recorder.height = height & ~1U;
  if (!check(MFStartup(MF_VERSION), "MFStartup")) {
    return;
  }
  IMFDXGIDeviceManager* manager = nullptr;
  UINT token = 0;
  if (!check(MFCreateDXGIDeviceManager(&token, &manager), "device manager") ||
      !check(manager->ResetDevice(device, token), "sharing the copy's graphics device with the encoder")) {
    return;
  }
  IMFAttributes* settings = nullptr;
  MFCreateAttributes(&settings, 4);
  // FOC_VIS_PLAINMP4: an ordinary MP4 instead of a fragmented one.
  settings->SetGUID(MF_TRANSCODE_CONTAINERTYPE, std::getenv("FOC_VIS_PLAINMP4") != nullptr
                                                    ? MFTranscodeContainerType_MPEG4
                                                    : MFTranscodeContainerType_FMPEG4);
  settings->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, 1);
  settings->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, 1);
  settings->SetUnknown(MF_SINK_WRITER_D3D_MANAGER, manager);
  if (!check(MFCreateSinkWriterFromURL(g_record_file.c_str(), nullptr, settings, &g_recorder.writer),
             "MP4 writer")) {
    return;
  }
  // Encoder choices for comparison runs: FOC_VIS_CODEC (h264 | hevc), FOC_VIS_KBPS,
  // FOC_VIS_BFRAMES, FOC_VIS_QVS (quality against speed, 0 fastest .. 100 best).
  const auto number = [](const char* name, unsigned fallback) {
    const char* text = std::getenv(name);
    return text != nullptr ? static_cast<unsigned>(std::atoi(text)) : fallback;
  };
  const char* codec = std::getenv("FOC_VIS_CODEC");
  const bool hevc = codec != nullptr && std::strcmp(codec, "hevc") == 0;
  const unsigned kbps = number("FOC_VIS_KBPS", 6000);
  IMFMediaType* encoded =
      picture_type(hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264, g_recorder.width, g_recorder.height);
  encoded->SetUINT32(MF_MT_AVG_BITRATE, kbps * 1000);
  const char* profile = std::getenv("FOC_VIS_PROFILE");
  const bool main_profile = profile != nullptr && std::strcmp(profile, "main") == 0;
  if (hevc) {
    encoded->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH265VProfile_Main_420_8);
    // Microsoft's HEVC encoder page lists the level without marking it optional.
    encoded->SetUINT32(MF_MT_MPEG2_LEVEL, number("FOC_VIS_LEVEL", eAVEncH265VLevel4_1));
  } else {
    encoded->SetUINT32(MF_MT_MPEG2_PROFILE, main_profile ? eAVEncH264VProfile_Main : eAVEncH264VProfile_High);
  }
  IMFMediaType* raw = picture_type(MFVideoFormat_ARGB32, g_recorder.width, g_recorder.height);
  // FOC_VIS_COLOR=709: say exactly which colour conversion is meant, on both sides.
  // Without it the converter and the television each make their own assumption.
  const bool tagged = std::getenv("FOC_VIS_COLOR") != nullptr;
  if (tagged) {
    encoded->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    encoded->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    encoded->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    encoded->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    raw->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    raw->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_sRGB);
    raw->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_0_255);
  }
  IMFAttributes* tuning = nullptr;
  MFCreateAttributes(&tuning, 4);
  // FOC_VIS_GOP: seconds between keyframes (default 2).
  tuning->SetUINT32(CODECAPI_AVEncMPVGOPSize, kFps * number("FOC_VIS_GOP", 2));
  if (std::getenv("FOC_VIS_BFRAMES") != nullptr) {
    tuning->SetUINT32(CODECAPI_AVEncMPVDefaultBPictureCount, number("FOC_VIS_BFRAMES", 0));
  }
  // FOC_VIS_QUALITY: aim for a picture quality (0..100) and let the bitrate follow,
  // instead of aiming for a bitrate.
  if (std::getenv("FOC_VIS_QUALITY") != nullptr) {
    tuning->SetUINT32(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_Quality);
    tuning->SetUINT32(CODECAPI_AVEncCommonQuality, number("FOC_VIS_QUALITY", 70));
  }
  if (std::getenv("FOC_VIS_QVS") != nullptr) {
    tuning->SetUINT32(CODECAPI_AVEncCommonQualityVsSpeed, number("FOC_VIS_QVS", 50));
  }
  note("RECORDER: profile %s, colour %s, rate control %s", hevc ? "main" : (main_profile ? "main" : "high"),
       tagged ? "declared BT.709 limited range" : "undeclared",
       std::getenv("FOC_VIS_QUALITY") != nullptr ? "by quality" : "by bitrate");
  note("RECORDER: %s at %u kbit/s, B-frames %s, quality-vs-speed %s", hevc ? "HEVC" : "H.264", kbps,
       std::getenv("FOC_VIS_BFRAMES") != nullptr ? std::getenv("FOC_VIS_BFRAMES") : "default",
       std::getenv("FOC_VIS_QVS") != nullptr ? std::getenv("FOC_VIS_QVS") : "default");
  if (!check(g_recorder.writer->AddStream(encoded, &g_recorder.video), "video stream") ||
      !check(g_recorder.writer->SetInputMediaType(g_recorder.video, raw, g_tune ? tuning : nullptr),
             "video input")) {
    return;
  }
  // Ask the encoder itself: which one it is, and whether it takes B-frames and more
  // reference frames when told directly (FOC_VIS_DIRECT_B, FOC_VIS_REFS), and what it
  // then reports back.
  {
    IMFTransform* transform = nullptr;
    if (SUCCEEDED(g_recorder.writer->GetServiceForStream(g_recorder.video, GUID_NULL, __uuidof(IMFTransform),
                                                         reinterpret_cast<void**>(&transform))) &&
        transform != nullptr) {
      IMFAttributes* about = nullptr;
      if (SUCCEEDED(transform->GetAttributes(&about)) && about != nullptr) {
        wchar_t name[256] = {};
        UINT32 length = 0;
        if (SUCCEEDED(about->GetString(MFT_FRIENDLY_NAME_Attribute, name, 255, &length))) {
          note("ENCODER: %s", pfc::stringcvt::string_utf8_from_wide(name).get_ptr());
        } else {
          note("ENCODER: gives no name");
        }
        UINT32 hardware = 0;
        about->GetUINT32(MFT_ENUM_HARDWARE_URL_Attribute, &hardware);
        about->Release();
      }
      transform->Release();
    }
    ICodecAPI* codec_api = nullptr;
    if (SUCCEEDED(g_recorder.writer->GetServiceForStream(g_recorder.video, GUID_NULL, __uuidof(ICodecAPI),
                                                         reinterpret_cast<void**>(&codec_api))) &&
        codec_api != nullptr) {
      const auto set = [codec_api](const GUID& what, const char* label, unsigned value) {
        VARIANT wanted;
        VariantInit(&wanted);
        wanted.vt = VT_UI4;
        wanted.ulVal = value;
        const HRESULT result = codec_api->SetValue(&what, &wanted);
        note("ENCODER: set %s = %u -> 0x%08lX", label, value, static_cast<unsigned long>(result));
      };
      const auto get = [codec_api](const GUID& what, const char* label) {
        VARIANT got;
        VariantInit(&got);
        const HRESULT result = codec_api->GetValue(&what, &got);
        if (SUCCEEDED(result)) {
          note("ENCODER: reports %s = %lu (supported: %s)", label, got.ulVal,
               codec_api->IsSupported(&what) == S_OK ? "yes" : "no");
        } else {
          note("ENCODER: %s not readable (0x%08lX; supported: %s)", label, static_cast<unsigned long>(result),
               codec_api->IsSupported(&what) == S_OK ? "yes" : "no");
        }
      };
      if (std::getenv("FOC_VIS_DIRECT_B") != nullptr) {
        VARIANT off;
        VariantInit(&off);
        off.vt = VT_BOOL;
        off.boolVal = VARIANT_FALSE;
        note("ENCODER: set low-latency off -> 0x%08lX",
             static_cast<unsigned long>(codec_api->SetValue(&CODECAPI_AVLowLatencyMode, &off)));
        set(CODECAPI_AVEncMPVDefaultBPictureCount, "B-frames", number("FOC_VIS_DIRECT_B", 2));
      }
      if (std::getenv("FOC_VIS_REFS") != nullptr) {
        set(CODECAPI_AVEncVideoMaxNumRefFrame, "reference frames", number("FOC_VIS_REFS", 4));
      }
      get(CODECAPI_AVEncMPVDefaultBPictureCount, "B-frames");
      get(CODECAPI_AVEncVideoMaxNumRefFrame, "reference frames");
      get(CODECAPI_AVEncCommonRateControlMode, "rate control mode");
      get(CODECAPI_AVEncCommonQualityVsSpeed, "quality-vs-speed");
      get(CODECAPI_AVEncCommonQuality, "quality");
      get(CODECAPI_AVEncMPVGOPSize, "keyframe interval in frames");
      codec_api->Release();
    } else {
      note("ENCODER: offers no settings interface");
    }
  }

  // Sound, so that the file can be judged by eye and ear. AAC here only because this
  // is a test file; the plugin's own audio stays lossless.
  IMFMediaType* compressed = nullptr;
  MFCreateMediaType(&compressed);
  compressed->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
  compressed->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
  compressed->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
  compressed->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate);
  compressed->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
  compressed->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000);
  IMFMediaType* pcm = nullptr;
  MFCreateMediaType(&pcm);
  pcm->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
  pcm->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
  pcm->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
  pcm->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate);
  pcm->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
  pcm->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
  pcm->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kRate * 4);
  if (!check(g_recorder.writer->AddStream(compressed, &g_recorder.audio), "audio stream") ||
      !check(g_recorder.writer->SetInputMediaType(g_recorder.audio, pcm, nullptr), "audio input") ||
      !check(g_recorder.writer->BeginWriting(), "starting the encoder")) {
    return;
  }
  if (!check(MFCreateVideoSampleAllocatorEx(__uuidof(IMFVideoSampleAllocatorEx),
                                            reinterpret_cast<void**>(&g_recorder.pool)),
             "texture pool") ||
      !check(g_recorder.pool->SetDirectXManager(manager), "texture pool device")) {
    return;
  }
  IMFAttributes* textures = nullptr;
  MFCreateAttributes(&textures, 1);
  textures->SetUINT32(MF_SA_D3D11_BINDFLAGS, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
  // FOC_VIS_POOL: the most textures the encoder may hold at once (each is one frame).
  const unsigned pool_limit = number("FOC_VIS_POOL", 16);
  note("RECORDER: texture pool limit %u", pool_limit);
  check(g_recorder.pool->InitializeSampleAllocatorEx(pool_limit < 2 ? pool_limit : 2, pool_limit, textures,
                                                     raw),
        "texture pool set-up");
  note("RECORDER: encoding %ux%u at %u fps on the copy's own graphics device", g_recorder.width,
       g_recorder.height, kFps);
}

void record_frame(IDXGISwapChain* chain) {
  const std::lock_guard<std::mutex> lock(g_recorder_mutex);
  // The video is exactly as long as the audio it was drawn from.
  const unsigned wanted = g_pcm.empty() ? 600 : static_cast<unsigned>(g_pcm.size() / 2 / (kRate / kFps));
  if (g_recorder.frames >= wanted) {
    g_recording_complete = true;
  }
  if (g_recorder.failed || g_recording_complete) {
    return;
  }
  ID3D11Texture2D* buffer = nullptr;
  if (FAILED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&buffer))) ||
      buffer == nullptr) {
    return;
  }
  ID3D11Device* device = nullptr;
  buffer->GetDevice(&device);
  ID3D11DeviceContext* context = nullptr;
  device->GetImmediateContext(&context);
  if (g_recorder.writer == nullptr) {
    D3D11_TEXTURE2D_DESC description = {};
    buffer->GetDesc(&description);
    start_recording(device, description.Width, description.Height);
  }
  IMFSample* sample = nullptr;
  if (!g_recorder.failed) {
    const auto pool_started = std::chrono::steady_clock::now();
    HRESULT allocated = g_recorder.pool->AllocateSample(&sample);
    for (int attempt = 0; allocated == MF_E_SAMPLEALLOCATOR_EMPTY && attempt < 2000; ++attempt) {
      ++g_pool_waits;
      Sleep(1);  // offline: wait for the encoder instead of dropping the frame
      allocated = g_recorder.pool->AllocateSample(&sample);
    }
    g_us_pool +=
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - pool_started)
            .count();
    check(allocated, "a texture for the frame");
  }
  if (!g_recorder.failed && sample != nullptr) {
    IMFMediaBuffer* media = nullptr;
    sample->GetBufferByIndex(0, &media);
    IMFDXGIBuffer* surface = nullptr;
    media->QueryInterface(__uuidof(IMFDXGIBuffer), reinterpret_cast<void**>(&surface));
    ID3D11Texture2D* target = nullptr;
    surface->GetResource(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&target));
    UINT index = 0;
    surface->GetSubresourceIndex(&index);
    const D3D11_BOX box = {0, 0, 0, g_recorder.width, g_recorder.height, 1};
    const auto copy_started = std::chrono::steady_clock::now();
    context->CopySubresourceRegion(target, index, 0, 0, 0, buffer, 0, &box);
    g_us_copy +=
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - copy_started)
            .count();
    const auto write_started = std::chrono::steady_clock::now();
    if (g_recorder.frames == 900 && !g_present_save.empty()) {
      D3D11_TEXTURE2D_DESC wanted = {};
      buffer->GetDesc(&wanted);
      wanted.Usage = D3D11_USAGE_STAGING;
      wanted.BindFlags = 0;
      wanted.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      wanted.MiscFlags = 0;
      ID3D11Texture2D* staging = nullptr;
      if (SUCCEEDED(device->CreateTexture2D(&wanted, nullptr, &staging))) {
        context->CopyResource(staging, buffer);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
          std::vector<unsigned> pixels;
          for (UINT row = 0; row < wanted.Height; ++row) {
            const auto* line = reinterpret_cast<const unsigned*>(
                static_cast<const unsigned char*>(mapped.pData) + static_cast<size_t>(row) * mapped.RowPitch);
            pixels.insert(pixels.end(), line, line + wanted.Width);
          }
          context->Unmap(staging, 0);
          save_picture(g_present_save, static_cast<int>(wanted.Width), static_cast<int>(wanted.Height),
                       pixels);
        }
        staging->Release();
      }
    }
    DWORD length = 0;
    media->GetMaxLength(&length);
    media->SetCurrentLength(length);
    const LONGLONG frame = g_recorder.frames;
    sample->SetSampleTime(frame * kTicks / kFps);
    sample->SetSampleDuration(kTicks / kFps);
    check(g_recorder.writer->WriteSample(g_recorder.video, sample), "writing a frame");
    target->Release();
    surface->Release();
    media->Release();
    sample->Release();

    // The sound of the same 1/60 s.
    const size_t per_frame = kRate / kFps;
    IMFMediaBuffer* sound = nullptr;
    MFCreateMemoryBuffer(static_cast<DWORD>(per_frame * 4), &sound);
    BYTE* bytes = nullptr;
    sound->Lock(&bytes, nullptr, nullptr);
    std::memset(bytes, 0, per_frame * 4);
    const size_t first = static_cast<size_t>(frame) * per_frame * 2;
    if (first < g_pcm.size()) {
      std::memcpy(bytes, &g_pcm[first], (std::min)(per_frame * 2, g_pcm.size() - first) * sizeof(short));
    }
    sound->Unlock();
    sound->SetCurrentLength(static_cast<DWORD>(per_frame * 4));
    IMFSample* heard = nullptr;
    MFCreateSample(&heard);
    heard->AddBuffer(sound);
    heard->SetSampleTime(frame * static_cast<LONGLONG>(per_frame) * kTicks / kRate);
    heard->SetSampleDuration(static_cast<LONGLONG>(per_frame) * kTicks / kRate);
    check(g_recorder.writer->WriteSample(g_recorder.audio, heard), "writing sound");
    heard->Release();
    sound->Release();
    g_us_write += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() -
                                                                        write_started)
                      .count();
    ++g_recorder.frames;
  }
  context->Release();
  device->Release();
  buffer->Release();
}

void finish_recording() {
  const std::lock_guard<std::mutex> lock(g_recorder_mutex);
  g_recording_complete = true;
  if (g_recorder.writer != nullptr) {
    check(g_recorder.writer->Finalize(), "finishing the file");
    note("RECORDER: %u frames written (%.1f s of video)%s", g_recorder.frames,
         static_cast<double>(g_recorder.frames) / kFps, g_recorder.failed ? ", WITH ERRORS" : "");
  }
}

// Render once, encode many: the frames exactly as drawn (B8G8R8A8, top-down), so that
// every encoder setting can be given identical input.
FILE* g_dump = nullptr;
unsigned g_dump_wanted = 0;
unsigned g_dumped = 0;

void dump_frame(IDXGISwapChain* chain) {
  ID3D11Texture2D* buffer = nullptr;
  if (g_dumped >= g_dump_wanted ||
      FAILED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&buffer))) ||
      buffer == nullptr) {
    return;
  }
  ID3D11Device* device = nullptr;
  buffer->GetDevice(&device);
  ID3D11DeviceContext* context = nullptr;
  device->GetImmediateContext(&context);
  D3D11_TEXTURE2D_DESC wanted = {};
  buffer->GetDesc(&wanted);
  static ID3D11Texture2D* staging = nullptr;
  if (staging == nullptr) {
    wanted.Usage = D3D11_USAGE_STAGING;
    wanted.BindFlags = 0;
    wanted.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    wanted.MiscFlags = 0;
    device->CreateTexture2D(&wanted, nullptr, &staging);
    note("DUMP: %ux%u frames, format %u", wanted.Width, wanted.Height, static_cast<unsigned>(wanted.Format));
  }
  if (staging != nullptr) {
    context->CopyResource(staging, buffer);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
      for (UINT row = 0; row < wanted.Height; ++row) {
        std::fwrite(
            static_cast<const unsigned char*>(mapped.pData) + static_cast<size_t>(row) * mapped.RowPitch, 4,
            wanted.Width, g_dump);
      }
      context->Unmap(staging, 0);
      ++g_dumped;
    }
  }
  context->Release();
  device->Release();
  buffer->Release();
  if (g_dumped >= g_dump_wanted) {
    std::fflush(g_dump);
    g_recording_complete = true;
    note("DUMP: %u frames written", g_dumped);
  }
}

void read_back_buffer(IDXGISwapChain* chain) {
  static const bool count_only = std::getenv("FOC_VIS_NOFRAME") != nullptr;
  if (count_only) {
    return;
  }
  if (g_dump != nullptr) {
    dump_frame(chain);
    return;
  }
  if (!g_record_file.empty()) {
    const auto began = std::chrono::steady_clock::now();
    record_frame(chain);
    g_present_read_microseconds +=
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - began)
            .count();
    return;
  }
  const auto started = std::chrono::steady_clock::now();
  ID3D11Texture2D* buffer = nullptr;
  if (FAILED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&buffer))) ||
      buffer == nullptr) {
    return;
  }
  ID3D11Device* device = nullptr;
  buffer->GetDevice(&device);
  ID3D11DeviceContext* context = nullptr;
  device->GetImmediateContext(&context);
  D3D11_TEXTURE2D_DESC description = {};
  buffer->GetDesc(&description);
  static ID3D11Texture2D* staging = nullptr;
  static UINT staging_width = 0;
  static UINT staging_height = 0;
  if (staging == nullptr || staging_width != description.Width || staging_height != description.Height) {
    if (staging != nullptr) {
      staging->Release();
      staging = nullptr;
    }
    D3D11_TEXTURE2D_DESC wanted = description;
    wanted.Usage = D3D11_USAGE_STAGING;
    wanted.BindFlags = 0;
    wanted.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    wanted.MiscFlags = 0;
    wanted.SampleDesc.Count = 1;
    device->CreateTexture2D(&wanted, nullptr, &staging);
    staging_width = description.Width;
    staging_height = description.Height;
    note("the copy's swap chain: %ux%u, format %u, %u samples", description.Width, description.Height,
         static_cast<unsigned>(description.Format), description.SampleDesc.Count);
  }
  if (staging != nullptr && description.SampleDesc.Count == 1) {
    context->CopyResource(staging, buffer);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
      unsigned sum = 0;
      std::vector<unsigned> pixels;
      const bool save = !g_present_save.empty() && g_presents.load() == 91;
      for (UINT row = 0; row < description.Height; ++row) {
        const auto* line = reinterpret_cast<const unsigned*>(static_cast<const unsigned char*>(mapped.pData) +
                                                             static_cast<size_t>(row) * mapped.RowPitch);
        for (UINT column = row % 7; column < description.Width; column += 7) {
          sum = sum * 31 + line[column];
        }
        if (save) {
          pixels.insert(pixels.end(), line, line + description.Width);
        }
      }
      context->Unmap(staging, 0);
      if (sum != g_present_previous) {
        g_present_previous = sum;
        ++g_present_distinct;
      }
      if (save) {
        save_picture(g_present_save, static_cast<int>(description.Width),
                     static_cast<int>(description.Height), pixels);
      }
    }
  }
  context->Release();
  device->Release();
  buffer->Release();
  g_present_read_microseconds +=
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started)
          .count();
}

using PresentFunction = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Function = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT,
                                                     const DXGI_PRESENT_PARAMETERS*);
void** g_chain_original = nullptr;

HRESULT STDMETHODCALLTYPE hooked_present(IDXGISwapChain* chain, UINT interval, UINT flags) {
  const unsigned number = ++g_presents;
  read_back_buffer(chain);
  (void)number;
  if (g_step_mode && g_withhold) {
    // The frame has been taken; nothing needs to reach a screen. Not presenting
    // also keeps Windows from telling the copy "your window is hidden", which makes
    // a well-behaved visualiser throttle itself.
    ++g_presents_withheld;
    return S_OK;
  }
  return seen_by_copy(
      reinterpret_cast<PresentFunction>(g_chain_original[8])(chain, g_step_mode ? 0 : interval, flags),
      flags);
}

HRESULT STDMETHODCALLTYPE hooked_present1(IDXGISwapChain1* chain, UINT interval, UINT flags,
                                          const DXGI_PRESENT_PARAMETERS* parameters) {
  const unsigned number = ++g_presents;
  read_back_buffer(chain);
  (void)number;
  if (g_step_mode && g_withhold) {
    ++g_presents_withheld;
    return S_OK;
  }
  return seen_by_copy(reinterpret_cast<Present1Function>(g_chain_original[22])(
                          chain, g_step_mode ? 0 : interval, flags, parameters),
                      flags);
}

void watch_chain(IDXGISwapChain1* chain, const char* how) {
  note("the copy created a swap chain (%s) at %p on thread %lu  <-- we now see its Present", how,
       static_cast<void*>(chain), GetCurrentThreadId());
  g_chain_table = private_table(chain, g_chain_original);
  g_chain_table[8] = reinterpret_cast<void*>(&hooked_present);
  g_chain_table[22] = reinterpret_cast<void*>(&hooked_present1);
}

void** g_factory_original = nullptr;
using ForComposition = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*,
                                                   IDXGIOutput*, IDXGISwapChain1**);
using ForHwnd = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                            const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*,
                                            IDXGISwapChain1**);

HRESULT STDMETHODCALLTYPE hooked_for_composition(IDXGIFactory2* factory, IUnknown* device,
                                                 const DXGI_SWAP_CHAIN_DESC1* description,
                                                 IDXGIOutput* output, IDXGISwapChain1** chain) {
  const HRESULT result =
      reinterpret_cast<ForComposition>(g_factory_original[24])(factory, device, description, output, chain);
  if (SUCCEEDED(result) && chain != nullptr && *chain != nullptr) {
    watch_chain(*chain, "for composition");
  }
  return result;
}

HRESULT STDMETHODCALLTYPE hooked_for_hwnd(IDXGIFactory2* factory, IUnknown* device, HWND window,
                                          const DXGI_SWAP_CHAIN_DESC1* description,
                                          const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,
                                          IDXGIOutput* output, IDXGISwapChain1** chain) {
  const HRESULT result = reinterpret_cast<ForHwnd>(g_factory_original[15])(
      factory, device, window, description, fullscreen, output, chain);
  if (SUCCEEDED(result) && chain != nullptr && *chain != nullptr) {
    watch_chain(*chain, "for a window");
  }
  return result;
}

HRESULT WINAPI hooked_create_factory(UINT flags, REFIID interface_id, void** factory) {
  const HRESULT result = CreateDXGIFactory2(flags, interface_id, factory);
  note("CreateDXGIFactory2 -> 0x%08lX on thread %lu", static_cast<unsigned long>(result),
       GetCurrentThreadId());
  if (SUCCEEDED(result) && factory != nullptr && *factory != nullptr && g_factory_table == nullptr) {
    g_factory_table = private_table(*factory, g_factory_original);
    g_factory_table[15] = reinterpret_cast<void*>(&hooked_for_hwnd);
    g_factory_table[24] = reinterpret_cast<void*>(&hooked_for_composition);
  }
  return result;
}

HRESULT WINAPI hooked_create_device(IDXGIAdapter* adapter, D3D_DRIVER_TYPE type, HMODULE software, UINT flags,
                                    const D3D_FEATURE_LEVEL* levels, UINT level_count, UINT version,
                                    ID3D11Device** device, D3D_FEATURE_LEVEL* level,
                                    ID3D11DeviceContext** context) {
  const HRESULT result = D3D11CreateDevice(adapter, type, software, flags | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                           levels, level_count, version, device, level, context);
  if (SUCCEEDED(result) && device != nullptr && *device != nullptr) {
    ID3D11Multithread* shared = nullptr;
    if (SUCCEEDED(
            (*device)->QueryInterface(__uuidof(ID3D11Multithread), reinterpret_cast<void**>(&shared)))) {
      shared->SetMultithreadProtected(TRUE);  // the encoder's threads will use it too
      shared->Release();
    }
  }
  note("D3D11CreateDevice(driver type %d, flags 0x%X) -> 0x%08lX on thread %lu", static_cast<int>(type),
       flags, static_cast<unsigned long>(result), GetCurrentThreadId());
  return result;
}

// "Is my window hidden?" - a visualiser that throttles itself when it is not on show
// is told that it is. (The window really is hidden from the user: it is cloaked.)
std::atomic<unsigned> g_cloak_questions{0};
HRESULT WINAPI hooked_window_attribute(HWND window, DWORD attribute, PVOID value, DWORD size) {
  const HRESULT result = DwmGetWindowAttribute(window, attribute, value, size);
  if (g_say_uncloaked && attribute == DWMWA_CLOAKED && value != nullptr && size >= sizeof(DWORD)) {
    ++g_cloak_questions;
    *static_cast<DWORD*>(value) = 0;
  }
  return result;
}

BOOL WINAPI hooked_is_visible(HWND window) {
  return g_say_visible ? TRUE : IsWindowVisible(window);
}
BOOL WINAPI hooked_is_iconic(HWND window) {
  return g_say_visible ? FALSE : IsIconic(window);
}

// ---- the copy's Direct2D window targets ---------------------------------------------
// A visualiser drawing with Direct2D into its window presents each frame in step
// with the display's refresh, so it can never draw faster than the display (and has
// no headroom at all on a 60 Hz one). The copy's Direct2D factory is given a private
// table (as for the swap chain above) whose "create a window target" asks for
// immediate presentation instead. Only the copy's factory object is changed.
void** g_d2d_table = nullptr;
void** g_d2d_original = nullptr;
std::atomic<unsigned> g_d2d_targets{0};
using CreateWindowTarget = HRESULT(STDMETHODCALLTYPE*)(ID2D1Factory*, const D2D1_RENDER_TARGET_PROPERTIES*,
                                                       const D2D1_HWND_RENDER_TARGET_PROPERTIES*,
                                                       ID2D1HwndRenderTarget**);

HRESULT STDMETHODCALLTYPE hooked_window_target(ID2D1Factory* factory,
                                               const D2D1_RENDER_TARGET_PROPERTIES* properties,
                                               const D2D1_HWND_RENDER_TARGET_PROPERTIES* window,
                                               ID2D1HwndRenderTarget** target) {
  constexpr size_t kCreateHwndRenderTarget = 14;
  D2D1_HWND_RENDER_TARGET_PROPERTIES changed = {};
  if (window != nullptr) {
    changed = *window;
    if (std::getenv("FOC_VIS_D2D_VSYNC") == nullptr) {
      changed.presentOptions =
          static_cast<D2D1_PRESENT_OPTIONS>(changed.presentOptions | D2D1_PRESENT_OPTIONS_IMMEDIATELY);
    }
    note("Direct2D window target %ux%u, present options 0x%X -> 0x%X on thread %lu", changed.pixelSize.width,
         changed.pixelSize.height, static_cast<unsigned>(window->presentOptions),
         static_cast<unsigned>(changed.presentOptions), GetCurrentThreadId());
  }
  ++g_d2d_targets;
  return reinterpret_cast<CreateWindowTarget>(g_d2d_original[kCreateHwndRenderTarget])(
      factory, properties, window != nullptr ? &changed : nullptr, target);
}

HRESULT WINAPI hooked_d2d_factory(D2D1_FACTORY_TYPE type, REFIID interface_id,
                                  const D2D1_FACTORY_OPTIONS* options, void** factory) {
  const HRESULT result = D2D1CreateFactory(type, interface_id, options, factory);
  note("D2D1CreateFactory -> 0x%08lX on thread %lu", static_cast<unsigned long>(result),
       GetCurrentThreadId());
  if (SUCCEEDED(result) && factory != nullptr && *factory != nullptr && g_d2d_table == nullptr) {
    g_d2d_table = private_table(*factory, g_d2d_original);
    g_d2d_table[14] = reinterpret_cast<void*>(&hooked_window_target);
  }
  return result;
}

struct Redirect {
  const char* library;
  const char* function;
  void* replacement;
};

// Rewrites entries of the import table of `module` (the private copy).
void redirect_imports(HMODULE module, const std::vector<Redirect>& redirects) {
  auto* base = reinterpret_cast<unsigned char*>(module);
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
  const IMAGE_DATA_DIRECTORY& directory = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (directory.VirtualAddress == 0) {
    return;
  }
  for (auto* imported = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + directory.VirtualAddress);
       imported->Name != 0; ++imported) {
    const char* library = reinterpret_cast<const char*>(base + imported->Name);
    if (imported->OriginalFirstThunk == 0) {
      continue;
    }
    const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + imported->OriginalFirstThunk);
    auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imported->FirstThunk);
    for (; names->u1.AddressOfData != 0; ++names, ++slots) {
      if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) {
        // Imported by number: a redirect names it "#<number>".
        const std::string numbered = "#" + std::to_string(IMAGE_ORDINAL(names->u1.Ordinal));
        for (const Redirect& redirect : redirects) {
          if (_stricmp(library, redirect.library) == 0 && numbered == redirect.function) {
            DWORD previous = 0;
            VirtualProtect(&slots->u1.Function, sizeof(void*), PAGE_READWRITE, &previous);
            slots->u1.Function = reinterpret_cast<ULONG_PTR>(redirect.replacement);
            VirtualProtect(&slots->u1.Function, sizeof(void*), previous, &previous);
            note("redirected the copy's %s!%s", library, redirect.function);
          }
        }
        continue;
      }
      const auto* by_name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
      for (const Redirect& redirect : redirects) {
        if (_stricmp(library, redirect.library) == 0 && std::strcmp(by_name->Name, redirect.function) == 0) {
          DWORD previous = 0;
          VirtualProtect(&slots->u1.Function, sizeof(void*), PAGE_READWRITE, &previous);
          slots->u1.Function = reinterpret_cast<ULONG_PTR>(redirect.replacement);
          VirtualProtect(&slots->u1.Function, sizeof(void*), previous, &previous);
          note("redirected the copy's %s!%s", library, redirect.function);
        }
      }
    }
  }
}

// The same for imports the copy loads on first use ("delay-loaded"), which sit in a
// table of their own. Writing our address into the slot means the first call comes
// straight to us and the loader's own late binding never runs for it.
void redirect_delayed_imports(HMODULE module, const std::vector<Redirect>& redirects) {
  auto* base = reinterpret_cast<unsigned char*>(module);
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
  const IMAGE_DATA_DIRECTORY& directory =
      headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
  if (directory.VirtualAddress == 0) {
    return;
  }
  for (auto* delayed = reinterpret_cast<const IMAGE_DELAYLOAD_DESCRIPTOR*>(base + directory.VirtualAddress);
       delayed->DllNameRVA != 0; ++delayed) {
    const char* library = reinterpret_cast<const char*>(base + delayed->DllNameRVA);
    const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + delayed->ImportNameTableRVA);
    auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + delayed->ImportAddressTableRVA);
    for (; names->u1.AddressOfData != 0; ++names, ++slots) {
      const std::string wanted =
          IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)
              ? "#" + std::to_string(IMAGE_ORDINAL(names->u1.Ordinal))
              : std::string(
                    reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData)->Name);
      for (const Redirect& redirect : redirects) {
        if (_stricmp(library, redirect.library) == 0 && wanted == redirect.function) {
          DWORD previous = 0;
          VirtualProtect(&slots->u1.Function, sizeof(void*), PAGE_READWRITE, &previous);
          slots->u1.Function = reinterpret_cast<ULONG_PTR>(redirect.replacement);
          VirtualProtect(&slots->u1.Function, sizeof(void*), previous, &previous);
          note("redirected the copy's %s!%s (loaded on first use)", library, redirect.function);
        }
      }
    }
  }
}

// Reads the window's picture into memory and returns a checksum of it; the picture
// itself is kept in `pixels` (32-bit, top-down).
bool g_read_by_copy = false;  // BitBlt from the window instead of PrintWindow
unsigned read_picture(HWND window, int width, int height, std::vector<unsigned>& pixels, HDC memory,
                      HBITMAP bitmap) {
  constexpr UINT kClientOnlyFullContent = 0x1 | 0x2;  // PW_CLIENTONLY | PW_RENDERFULLCONTENT
  if (g_read_by_copy) {
    const HDC source = GetDC(window);
    BitBlt(memory, 0, 0, width, height, source, 0, 0, SRCCOPY);
    ReleaseDC(window, source);
  } else {
    PrintWindow(window, memory, kClientOnlyFullContent);
  }
  BITMAPINFO info = {};
  info.bmiHeader.biSize = sizeof(info.bmiHeader);
  info.bmiHeader.biWidth = width;
  info.bmiHeader.biHeight = -height;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  pixels.resize(static_cast<size_t>(width) * static_cast<size_t>(height));
  GetDIBits(memory, bitmap, 0, static_cast<UINT>(height), pixels.data(), &info, DIB_RGB_COLORS);
  unsigned sum = 0;
  for (size_t index = 0; index < pixels.size(); index += 7) {
    sum = sum * 31 + pixels[index];
  }
  return sum;
}

void save_picture(const std::string& file, int width, int height, const std::vector<unsigned>& pixels) {
  FILE* out = std::fopen(file.c_str(), "wb");
  if (out == nullptr) {
    return;
  }
  BITMAPFILEHEADER header = {};
  BITMAPINFOHEADER info = {};
  info.biSize = sizeof(info);
  info.biWidth = width;
  info.biHeight = -height;
  info.biPlanes = 1;
  info.biBitCount = 32;
  header.bfType = 0x4D42;
  header.bfOffBits = sizeof(header) + sizeof(info);
  header.bfSize = header.bfOffBits + static_cast<DWORD>(pixels.size() * 4);
  std::fwrite(&header, sizeof(header), 1, out);
  std::fwrite(&info, sizeof(info), 1, out);
  std::fwrite(pixels.data(), 4, pixels.size(), out);
  std::fclose(out);
}

// Offline rendering: for each frame, move the clock on by exactly 1/60 s, fire the
// copy's timers, let it paint, read the picture. As fast as the machine goes.
void step_frames(HWND element, int seconds) {
  RECT area = {};
  GetClientRect(element, &area);
  const int width = area.right;
  const int height = area.bottom;
  const HDC screen = GetDC(nullptr);
  const HDC memory = CreateCompatibleDC(screen);
  const HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
  SelectObject(memory, bitmap);
  ReleaseDC(nullptr, screen);
  std::vector<unsigned> pixels;
  const char* frames_to = std::getenv("FOC_VIS_FRAMES");
  const bool read_back = std::getenv("FOC_VIS_NOREAD") == nullptr;
  if (frames_to != nullptr) {
    g_present_save = std::string(frames_to) + "-present.bmp";
    g_swap_save = std::string(frames_to) + "-swap.bmp";
  }
  g_read_by_copy = std::getenv("FOC_VIS_BITBLT") != nullptr;
  double read_seconds = 0.0;

  unsigned steps = 0;
  unsigned changed = 0;
  unsigned previous = 0;
  const unsigned time_before = g_time_calls.load();
  const auto started = std::chrono::steady_clock::now();
  const auto deadline = started + std::chrono::seconds(seconds);
  while (std::chrono::steady_clock::now() < deadline && !g_recording_complete) {
    if (g_swaps.load() == 0 && g_presents.load() == 0) {
      g_virtual_time.store(static_cast<double>(steps) / 60.0);  // otherwise each finished frame moves it
      g_pace_time.store(static_cast<double>(steps) / 60.0);
    }
    std::vector<TimerRecord> timers;
    {
      const std::lock_guard<std::mutex> lock(g_timer_mutex);
      timers = g_timers;
    }
    for (const TimerRecord& timer : timers) {
      if (timer.procedure != nullptr) {
        timer.procedure(timer.window, WM_TIMER, timer.id, GetTickCount());
      } else {
        SendMessageW(timer.window, WM_TIMER, timer.id, 0);
      }
    }
    std::vector<QueueTimer> one_shots;
    {
      const std::lock_guard<std::mutex> lock(g_timer_mutex);
      one_shots.swap(g_queue_pending);
    }
    for (const QueueTimer& timer : one_shots) {
      timer.callback(timer.parameter, TRUE);
    }
    if (g_gate_waits) {
      // A drawing thread of the copy's own, which draws when its clock says a frame's
      // time has passed. Move the clock to the next frame's time, let the thread take
      // its turn, and wait for that frame to be presented before moving on. The
      // clock therefore advances exactly one frame per picture.
      // "A frame is finished" is the copy presenting one, when it presents; otherwise
      // it is its drawing thread coming back to its pacing wait.
      const bool presents = g_presents.load() > 0;
      const auto progress = [presents] { return presents ? g_presents.load() : g_gated_waits.load(); };
      const unsigned presented = progress();
      const bool driven = presented > 0;
      if (presents) {
        g_virtual_time.store((static_cast<double>(presented) + 1.0) / 60.0);
      }
      // A fixed step a little longer than a frame, so that by the copy's own schedule
      // it is always time: the same every run (the nudging below is only a fallback).
      g_pace_time.store(g_pace_time.load() + 0.0170);
      const auto wait_started = std::chrono::steady_clock::now();
      const auto give_up = wait_started + std::chrono::milliseconds(driven ? 100 : 5);
      auto last_nudge = wait_started;
      auto last_release = wait_started;
      SetEvent(g_step_event);  // one release: one frame
      do {
        run_queued_callbacks();
        MSG waiting;
        while (PeekMessageW(&waiting, nullptr, 0, 0, PM_REMOVE) != 0) {
          TranslateMessage(&waiting);
          DispatchMessageW(&waiting);
          ++g_messages_while_waiting;
        }
        Sleep(0);
        const auto now = std::chrono::steady_clock::now();
        if (progress() == presented && now - last_nudge > std::chrono::milliseconds(1)) {
          last_nudge = now;
          g_pace_time.store(g_pace_time.load() + 0.0005);
          ++g_pace_nudges;
        }
        // A copy that presents may pass through its wait several times before it
        // draws; release it again if nothing has come of the first.
        if (presents && progress() == presented && now - last_release > std::chrono::milliseconds(2)) {
          last_release = now;
          SetEvent(g_step_event);
        }
      } while (progress() == presented && std::chrono::steady_clock::now() < give_up);
      g_us_host_wait += std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - wait_started)
                            .count();
      // FOC_VIS_REALTIME: one frame per 1/60 s of real time, as when casting, instead
      // of as fast as possible. For measuring what the pipeline costs in normal use.
      static const bool real_time = std::getenv("FOC_VIS_REALTIME") != nullptr;
      if (real_time) {
        std::this_thread::sleep_until(
            started +
            std::chrono::microseconds((static_cast<long long>(g_presents.load()) * 1'000'000) / 60));
      }
      if (driven && progress() == presented) {
        if (g_host_gave_up.fetch_add(1) < 4) {
          note_stack_of(g_wait_object.last_thread.load(),
                        "the copy's drawing thread, when the host gave up waiting");
        }
      }
    }
    run_queued_callbacks();
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    RedrawWindow(element, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
    if (read_back) {
      const auto read_started = std::chrono::steady_clock::now();
      const unsigned sum = read_picture(element, width, height, pixels, memory, bitmap);
      read_seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - read_started).count();
      if (sum != previous) {
        ++changed;
        previous = sum;
      }
      if (frames_to != nullptr && (steps == 90 || steps == 91)) {
        save_picture(std::string(frames_to) + (steps == 90 ? "-a.bmp" : "-b.bmp"), width, height, pixels);
      }
    }
    ++steps;
  }
  const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  finish_recording();
  note(
      "STEP RESULT: %u frames in %.2f s = %.0f frames/s, i.e. %.2fx real time at 60 fps; picture read back: "
      "%s; "
      "%u of them differed from the one before",
      steps, wall, steps / wall, steps / wall / 60.0, read_back ? "yes" : "no", changed);
  note("  read-back by %s: %.2f ms per frame of %dx%d", g_read_by_copy ? "BitBlt" : "PrintWindow",
       steps > 0 ? read_seconds * 1000.0 / steps : 0.0, width, height);
  if (g_presents.load() > 0) {
    note(
        "  at the copy's own Present: %u frames = %.0f frames/s (%.2fx real time), %u distinct, %.2f ms per "
        "read",
        g_presents.load(), g_presents.load() / wall, g_presents.load() / wall / 60.0,
        g_present_distinct.load(),
        static_cast<double>(g_present_read_microseconds.load()) / 1000.0 / g_presents.load());
  }
  if (g_swaps.load() > 0) {
    note(
        "  at the copy's own buffer swap: %u frames = %.0f frames/s (%.2fx real time), %u distinct, %.2f ms "
        "per read",
        g_swaps.load(), g_swaps.load() / wall, g_swaps.load() / wall / 60.0, g_swap_distinct.load(),
        static_cast<double>(g_swap_read_microseconds.load()) / 1000.0 / g_swaps.load());
  }
  note("  asked whether its window is hidden: %u times", g_cloak_questions.load());
  note(
      "  TIME: pool wait %.0f ms (%u waits), card copy %.0f ms, writer %.0f ms, host waiting for presents "
      "%.0f ms (gave up %u times, %u messages handled meanwhile, pacing clock nudged %u times and now %.2f s "
      "ahead of the music), wall %.0f ms",
      g_us_pool.load() / 1000.0, g_pool_waits.load(), g_us_copy.load() / 1000.0, g_us_write.load() / 1000.0,
      g_us_host_wait.load() / 1000.0, g_host_gave_up.load(), g_messages_while_waiting.load(),
      g_pace_nudges.load(), g_pace_time.load() - g_virtual_time.load(), wall * 1000.0);
  note(
      "  Windows answered its presents: %u ok, %u OCCLUDED (%s the copy), %u other; %u were test-only "
      "presents",
      g_present_ok.load(), g_present_occluded.load(), g_hide_occlusion ? "hidden from" : "shown to",
      g_present_other.load(), g_present_tests.load());
  note("  clock reads: %u high-resolution, %u wall; %u main-thread call-backs run by us",
       g_counter_reads.load(), g_wall_reads.load(), g_callbacks_run.load());
  note("  per frame: %.2f time requests; in total %u invalidations, %u buffer swaps, %u timers held",
       steps > 0 ? static_cast<double>(g_time_calls.load() - time_before) / steps : 0.0,
       g_invalidations.load(), g_swaps.load(), static_cast<unsigned>(g_timers.size()));
  DeleteObject(bitmap);
  DeleteDC(memory);
}

std::atomic<unsigned> g_channels{2};
// The audio the copy is fed: a 16-bit stereo 44.1 kHz WAV file (FOC_VIS_AUDIO), or
// the synthetic tones below when there is none.
void load_wav(const char* file) {
  FILE* in = std::fopen(file, "rb");
  if (in == nullptr) {
    return;
  }
  std::fseek(in, 0, SEEK_END);
  const long size = std::ftell(in);
  std::fseek(in, 0, SEEK_SET);
  std::vector<unsigned char> bytes(static_cast<size_t>(size));
  std::fread(bytes.data(), 1, bytes.size(), in);
  std::fclose(in);
  for (size_t at = 12; at + 8 <= bytes.size();) {
    const unsigned length =
        bytes[at + 4] | (bytes[at + 5] << 8) | (bytes[at + 6] << 16) | (bytes[at + 7] << 24);
    if (std::memcmp(&bytes[at], "data", 4) == 0) {
      const size_t count = (std::min)(static_cast<size_t>(length), bytes.size() - at - 8) / 2;
      g_pcm.resize(count);
      std::memcpy(g_pcm.data(), &bytes[at + 8], count * 2);
      break;
    }
    at += 8 + length + (length & 1);
  }
  note("audio file: %.1f s of 16-bit stereo", static_cast<double>(g_pcm.size() / 2) / kRate);
}

void fill_audio(audio_chunk& chunk, double offset, double length) {
  const unsigned channels = g_channels.load();
  if (!g_pcm.empty()) {
    const auto samples = static_cast<size_t>((std::max)(1.0, length * kRate));
    const auto first = static_cast<long long>(offset * kRate);
    chunk.set_srate(kRate);
    chunk.set_channels(channels);
    chunk.set_data_size(samples * channels);
    audio_sample* data = chunk.get_data();
    const auto frames = static_cast<long long>(g_pcm.size() / 2);
    for (size_t index = 0; index < samples; ++index) {
      const long long frame = first + static_cast<long long>(index);
      const bool inside = frame >= 0 && frame < frames;
      const double left = inside ? g_pcm[static_cast<size_t>(frame) * 2] / 32768.0 : 0.0;
      const double right = inside ? g_pcm[static_cast<size_t>(frame) * 2 + 1] / 32768.0 : 0.0;
      if (channels == 1) {
        data[index] = static_cast<audio_sample>((left + right) / 2);
      } else {
        data[index * 2] = static_cast<audio_sample>(left);
        data[index * 2 + 1] = static_cast<audio_sample>(right);
      }
    }
    chunk.set_sample_count(samples);
    return;
  }
  const auto samples = static_cast<size_t>((std::max)(1.0, length * kRate));
  chunk.set_srate(kRate);
  chunk.set_channels(channels);
  chunk.set_data_size(samples * channels);
  audio_sample* data = chunk.get_data();
  for (size_t index = 0; index < samples; ++index) {
    const double time = offset + static_cast<double>(index) / kRate;
    const double sweep = 600.0 + 400.0 * std::sin(2 * kPi * 0.2 * time);
    const double value =
        0.5 * std::sin(2 * kPi * 220.0 * time) * (0.5 + 0.5 * std::sin(2 * kPi * 0.5 * time)) +
        0.3 * std::sin(2 * kPi * sweep * time);
    for (unsigned channel = 0; channel < channels; ++channel) {
      data[index * channels + channel] = static_cast<audio_sample>(value);
    }
  }
  chunk.set_sample_count(samples);
}

// Magnitudes of a windowed FFT of `samples` (one channel, a power of two long),
// scaled so that a full-scale sine reads about 1.
std::vector<double> magnitudes(std::vector<std::complex<double>> samples) {
  const size_t count = samples.size();
  for (size_t index = 0; index < count; ++index) {
    samples[index] *= 0.5 - 0.5 * std::cos(2 * kPi * static_cast<double>(index) / static_cast<double>(count));
  }
  for (size_t index = 1, reversed = 0; index < count; ++index) {
    size_t bit = count >> 1;
    for (; (reversed & bit) != 0; bit >>= 1) {
      reversed ^= bit;
    }
    reversed ^= bit;
    if (index < reversed) {
      std::swap(samples[index], samples[reversed]);
    }
  }
  for (size_t length = 2; length <= count; length <<= 1) {
    const std::complex<double> step = std::polar(1.0, -2 * kPi / static_cast<double>(length));
    for (size_t start = 0; start < count; start += length) {
      std::complex<double> twist = 1.0;
      for (size_t index = 0; index < length / 2; ++index) {
        const std::complex<double> even = samples[start + index];
        const std::complex<double> odd = samples[start + index + length / 2] * twist;
        samples[start + index] = even + odd;
        samples[start + index + length / 2] = even - odd;
        twist *= step;
      }
    }
  }
  std::vector<double> result(count / 2);
  for (size_t bin = 0; bin < result.size(); ++bin) {
    result[bin] = std::abs(samples[bin]) * 4.0 / static_cast<double>(count);
  }
  return result;
}

// The spectrum of `source` (interleaved), written per channel into `spectrum`.
void spectrum_of(const audio_sample* source, size_t frames, unsigned channels, size_t first, size_t fft_size,
                 audio_chunk& spectrum) {
  const size_t bins = fft_size / 2;
  spectrum.set_srate(kRate);
  spectrum.set_channels(channels);
  spectrum.set_data_size(bins * channels);
  audio_sample* out = spectrum.get_data();
  for (unsigned channel = 0; channel < channels; ++channel) {
    std::vector<std::complex<double>> samples(fft_size);
    for (size_t index = 0; index < fft_size; ++index) {
      const size_t frame = first + index;
      samples[index] = frame < frames ? static_cast<double>(source[frame * channels + channel]) : 0.0;
    }
    const std::vector<double> values = magnitudes(std::move(samples));
    for (size_t bin = 0; bin < bins; ++bin) {
      out[bin * channels + channel] = static_cast<audio_sample>(values[bin]);
    }
  }
  spectrum.set_sample_count(bins);
}

size_t power_of_two_at_most(size_t value) {
  size_t result = 2;
  while (result * 2 <= value) {
    result *= 2;
  }
  return result;
}

void fill_spectrum(audio_chunk& chunk, double offset, unsigned fft_size) {
  const size_t size = power_of_two_at_most(fft_size >= 2 ? fft_size : 2);
  audio_chunk_impl audio;
  fill_audio(audio, offset - (static_cast<double>(size) / kRate) / 2, static_cast<double>(size) / kRate);
  spectrum_of(audio.get_data(), audio.get_sample_count(), audio.get_channels(), 0, size, chunk);
}

class FakeStream : public visualisation_stream_v3 {
 public:
  bool get_absolute_time(double& value) override {
    value = clock_now();
    if (g_time_calls.fetch_add(1) == 0) {
      g_stream_thread = GetCurrentThreadId();
      note("first get_absolute_time on thread %lu", GetCurrentThreadId());
    }
    return true;
  }
  bool get_chunk_absolute(audio_chunk& chunk, double offset, double length) override {
    if (g_chunk_calls.fetch_add(1) == 0) {
      note("first get_chunk_absolute(offset %.3f, length %.4f) on thread %lu", offset, length,
           GetCurrentThreadId());
    }
    fill_audio(chunk, offset, length);
    return true;
  }
  bool get_spectrum_absolute(audio_chunk& chunk, double offset, unsigned fft_size) override {
    if (g_spectrum_calls.fetch_add(1) == 0) {
      note("first get_spectrum_absolute(offset %.3f, fft %u) on thread %lu", offset, fft_size,
           GetCurrentThreadId());
    }
    fill_spectrum(chunk, offset, fft_size);
    return true;
  }
  void make_fake_chunk_absolute(audio_chunk& chunk, double offset, double length) override {
    fill_audio(chunk, offset, length);
  }
  void make_fake_spectrum_absolute(audio_chunk& chunk, double offset, unsigned fft_size) override {
    fill_spectrum(chunk, offset, fft_size);
  }
  void request_backlog(double time) override { note("request_backlog(%.3f)", time); }
  void set_channel_mode(t_uint32 mode) override {
    note("set_channel_mode(%u)", mode);
    g_channels = mode == channel_mode_mono ? 1U : 2U;
  }
  void chunk_to_spectrum(const audio_chunk& chunk, audio_chunk& spectrum, double centre_offset) override {
    // The real thing: the spectrum of the audio it was handed, not a canned one.
    const size_t frames = chunk.get_sample_count();
    const size_t size = power_of_two_at_most(frames >= 2 ? frames : 2);
    const auto centre = static_cast<size_t>((std::max)(0.0, centre_offset * chunk.get_srate()));
    const size_t first =
        centre > size / 2 ? (std::min)(centre - size / 2, frames > size ? frames - size : 0) : 0;
    spectrum_of(chunk.get_data(), frames, chunk.get_channels(), first, size, spectrum);
    spectrum.set_srate(chunk.get_srate());
  }
};

class FakeManager : public visualisation_manager {
 public:
  void create_stream(service_ptr_t<visualisation_stream>& out, unsigned flags) override {
    note("create_stream(flags %u) on thread %lu  <-- the copy asked for its audio feed and got ours", flags,
         GetCurrentThreadId());
    out = new service_impl_t<FakeStream>();
  }
};

// Playback events for the copy. The real service accepts registrations only from
// foobar2000's main thread, and the copy should hear about OUR stream anyway, not
// about what the main player is doing. For now registrations are only recorded.
std::vector<play_callback*> g_registered_listeners;
class FakePlayCallbacks : public play_callback_manager_v2 {
 public:
  void register_callback(play_callback* callback, unsigned flags, bool forward_status) override {
    g_registered_listeners.push_back(callback);
    note("register_callback(%p, flags 0x%X, forward status %d) on thread %lu  <-- answered by us",
         static_cast<void*>(callback), flags, forward_status ? 1 : 0, GetCurrentThreadId());
  }
  void unregister_callback(play_callback* callback) override {
    std::erase(g_registered_listeners, callback);
    note("unregister_callback(%p)", static_cast<void*>(callback));
  }
  void set_callback_merit(play_callback* callback, fb2k::callback_merit_t /*merit*/) override {
    note("set_callback_merit(%p)", static_cast<void*>(callback));
  }
};

// The track the copy is told is playing (FOC_VIS_TRACK), if any.
metadb_handle_ptr g_track;

// Playback state for the copy: what OUR stream is doing ("playing", at our clock),
// not what the main player is doing. The real service is main-thread only.
class FakePlayback : public playback_control_v4 {
 public:
  bool get_now_playing(metadb_handle_ptr& out) override {
    out = g_track;
    return g_track.is_valid();
  }
  void start(t_track_command /*command*/, bool /*paused*/) override {}
  void stop() override {}
  bool is_playing() override {
    if (!asked_.exchange(true)) {
      note("playback_control::is_playing on thread %lu  <-- answered by us: playing", GetCurrentThreadId());
    }
    return true;
  }
  bool is_paused() override { return false; }
  void pause(bool /*state*/) override {}
  bool get_stop_after_current() override { return false; }
  void set_stop_after_current(bool /*state*/) override {}
  void set_volume(float /*value*/) override {}
  float get_volume() override { return 0.0F; }
  void volume_up() override {}
  void volume_down() override {}
  void volume_mute_toggle() override {}
  void playback_seek(double /*time*/) override {}
  void playback_seek_delta(double /*delta*/) override {}
  bool playback_can_seek() override { return false; }
  double playback_get_position() override { return clock_now(); }
  bool playback_format_title(titleformat_hook* /*hook*/, pfc::string_base& out,
                             const service_ptr_t<class titleformat_object>& /*script*/,
                             titleformat_text_filter* /*filter*/, t_display_level /*level*/) override {
    out.reset();
    return false;
  }
  float get_volume_step() override { return 1.0F; }
  bool custom_volume_is_active() override { return false; }
  int custom_volume_get() override { return 0; }
  void custom_volume_set(int /*value*/) override {}
  int custom_volume_min() override { return 0; }
  int custom_volume_max() override { return 0; }
  void restart() override {}
  service_ptr_t<class volume_control> get_volume_interface() override { return nullptr; }

 private:
  std::atomic<bool> asked_{false};
};

// The media library, for the copy: "there is none". The real one is main-thread only,
// and a visualiser has no business changing it.
class FakeLibrary : public library_manager_v6 {
 public:
  bool is_item_in_library(const metadb_handle_ptr& /*item*/) override {
    if (!asked_.exchange(true)) {
      note("library_manager::is_item_in_library on thread %lu  <-- answered by us: no", GetCurrentThreadId());
    }
    return false;
  }
  bool is_item_addable(const metadb_handle_ptr& /*item*/) override { return false; }
  bool is_path_addable(const char* /*path*/) override { return false; }
  bool get_relative_path(const metadb_handle_ptr& /*item*/, pfc::string_base& /*out*/) override {
    return false;
  }
  void enum_items(enum_callback& /*callback*/) override {}
  void add_items(const pfc::list_base_const_t<metadb_handle_ptr>& /*data*/) override {}
  void remove_items(const pfc::list_base_const_t<metadb_handle_ptr>& /*data*/) override {}
  void add_items_async(const pfc::list_base_const_t<metadb_handle_ptr>& /*data*/) override {}
  void on_files_deleted_sorted(const pfc::list_base_const_t<const char*>& /*data*/) override {}
  void get_all_items(pfc::list_base_t<metadb_handle_ptr>& out) override { out.remove_all(); }
  bool is_library_enabled() override { return false; }
  void show_preferences() override {}
  void rescan() override {}
  void check_dead_entries(const pfc::list_base_t<metadb_handle_ptr>& /*list*/) override {}
  bool is_rescan_running() override { return false; }
  void rescan_async(fb2k::hwnd_t /*parent*/, completion_notify_ptr /*notify*/) override {}
  void check_dead_entries_async(const pfc::list_base_const_t<metadb_handle_ptr>& /*list*/,
                                fb2k::hwnd_t /*parent*/, completion_notify_ptr /*notify*/) override {}
  bool get_new_file_pattern_tracks(pfc::string_base& /*directory*/, pfc::string_base& /*format*/) override {
    return false;
  }
  bool get_new_file_pattern_images(pfc::string_base& /*directory*/, pfc::string_base& /*format*/) override {
    return false;
  }
  void register_callback(library_callback_dynamic* /*callback*/) override {}
  void unregister_callback(library_callback_dynamic* /*callback*/) override {}
  void register_callback_v2(library_callback_v2_dynamic* /*callback*/) override {}
  void unregister_callback_v2(library_callback_v2_dynamic* /*callback*/) override {}
  bool is_initialized() override { return true; }
  size_t library_status(const GUID& /*what*/, size_t /*first*/, void* /*second*/, size_t /*bytes*/) override {
    return 0;
  }
  void set_callback_merit(library_callback_v2_dynamic* /*callback*/,
                          fb2k::callback_merit_t /*merit*/) override {}

 private:
  std::atomic<bool> asked_{false};
};

// DSP settings, for the copy: "no DSPs". The real service is main-thread only.
class FakeDsp : public dsp_config_manager_v3 {
 public:
  void get_core_settings(dsp_chain_config& out) override {
    note("dsp_config_manager::get_core_settings on thread %lu  <-- answered by us: none",
         GetCurrentThreadId());
    out.remove_all();
  }
  void set_core_settings(const dsp_chain_config& /*data*/) override {}
  bool configure_popup(dsp_chain_config& /*data*/, fb2k::hwnd_t /*parent*/, const char* /*title*/) override {
    return false;
  }
  fb2k::hwnd_t configure_embedded(const dsp_chain_config& /*data*/, fb2k::hwnd_t /*parent*/, unsigned /*id*/,
                                  bool /*from_modal*/) override {
    return nullptr;
  }
  void configure_embedded_retrieve(fb2k::hwnd_t /*window*/, dsp_chain_config& /*data*/) override {}
  void configure_embedded_change(fb2k::hwnd_t /*window*/, const dsp_chain_config& /*data*/) override {}
  size_t get_preset_count() override { return 0; }
  void get_preset_name(size_t /*index*/, pfc::string_base& out) override { out.reset(); }
  void get_preset_data(size_t /*index*/, dsp_chain_config& out) override { out.remove_all(); }
  void select_preset(size_t /*which*/) override {}
  size_t get_selected_preset() override { return 0; }
  service_ptr acquire_live_edit_scope() override { return nullptr; }
  bool test_live_edit_scope() override { return false; }
};

// "Call me back on the main thread", for the copy: its main thread is ours, so the
// calls are queued here and run by the host's loop (run_queued_callbacks).
std::mutex g_callback_mutex;
std::vector<service_ptr_t<main_thread_callback>> g_callback_queue;

class FakeMainThreadCallbacks : public main_thread_callback_manager {
 public:
  void add_callback(service_ptr_t<main_thread_callback> callback) override {
    const std::lock_guard<std::mutex> lock(g_callback_mutex);
    g_callback_queue.push_back(callback);
  }
};

void run_queued_callbacks() {
  std::vector<service_ptr_t<main_thread_callback>> ready;
  {
    const std::lock_guard<std::mutex> lock(g_callback_mutex);
    ready.swap(g_callback_queue);
  }
  for (service_ptr_t<main_thread_callback>& callback : ready) {
    callback->callback_run();
    ++g_callbacks_run;
  }
}

// What the private copy sees as "foobar2000".
class HostApi : public foobar2000_api {
 public:
  HostApi(foobar2000_api* real, DWORD thread) : real_(real), thread_(thread) {
    manager_ = new service_impl_t<FakeManager>();
    play_callbacks_ = new service_impl_t<FakePlayCallbacks>();
    playback_ = new service_impl_t<FakePlayback>();
    library_ = new service_impl_t<FakeLibrary>();
    dsp_ = new service_impl_t<FakeDsp>();
    callbacks_ = new service_impl_t<FakeMainThreadCallbacks>();
  }
  void set_client(foobar2000_client* client) { client_ = client; }

  service_class_ref service_enum_find_class(const GUID& guid) override {
    const std::lock_guard<std::mutex> lock(mutex_);
    for (Entry& entry : classes_) {
      if (entry.guid == guid) {
        return &entry;
      }
    }
    classes_.push_back(Entry{guid, real_->service_enum_find_class(guid), {}});
    Entry& entry = classes_.back();
    if (client_ != nullptr) {
      for (service_factory_base* factory = client_->get_service_list(); factory != nullptr;
           factory = factory->__internal__next) {
        if (factory->get_class_guid() == guid) {
          entry.local.push_back(factory);
        }
      }
    }
    note("service class %s: %u in foobar2000, %u in the copy (asked on thread %lu)", text_of(guid).c_str(),
         static_cast<unsigned>(real_->service_enum_get_count(entry.real)),
         static_cast<unsigned>(entry.local.size()), GetCurrentThreadId());
    return &entry;
  }
  t_size service_enum_get_count(service_class_ref reference) override {
    const Entry& entry = *static_cast<const Entry*>(reference);
    if (entry.guid == visualisation_manager::class_guid || entry.guid == play_callback_manager::class_guid ||
        entry.guid == playback_control::class_guid || entry.guid == library_manager::class_guid ||
        entry.guid == dsp_config_manager::class_guid ||
        entry.guid == main_thread_callback_manager::class_guid) {
      return 1;
    }
    return real_->service_enum_get_count(entry.real) + entry.local.size();
  }
  bool service_enum_create(service_ptr_t<service_base>& out, service_class_ref reference,
                           t_size index) override {
    const Entry& entry = *static_cast<const Entry*>(reference);
    if (entry.guid == visualisation_manager::class_guid) {
      out = manager_;
      return true;
    }
    if (entry.guid == play_callback_manager::class_guid) {
      out = play_callbacks_;
      return true;
    }
    if (entry.guid == playback_control::class_guid) {
      out = playback_;
      return true;
    }
    if (entry.guid == library_manager::class_guid) {
      out = library_;
      return true;
    }
    if (entry.guid == dsp_config_manager::class_guid) {
      out = dsp_;
      return true;
    }
    if (entry.guid == main_thread_callback_manager::class_guid) {
      out = callbacks_;
      return true;
    }
    const t_size real_count = real_->service_enum_get_count(entry.real);
    if (index < real_count) {
      return real_->service_enum_create(out, entry.real, index);
    }
    if (index - real_count < entry.local.size()) {
      entry.local[index - real_count]->instance_create(out);
      return true;
    }
    return false;
  }
  fb2k::hwnd_t get_main_window() override { return real_->get_main_window(); }
  // For the copy, "the main thread" is the thread we run it on.
  bool assert_main_thread() override { return GetCurrentThreadId() == thread_; }
  bool is_main_thread() override { return GetCurrentThreadId() == thread_; }
  bool is_shutting_down() override { return real_->is_shutting_down(); }
  const char* get_profile_path() override { return real_->get_profile_path(); }
  bool is_initializing() override { return false; }
  bool is_portable_mode_enabled() override { return real_->is_portable_mode_enabled(); }
  bool is_quiet_mode_enabled() override { return real_->is_quiet_mode_enabled(); }

 private:
  struct Entry {
    GUID guid;
    service_class_ref real;
    std::vector<service_factory_base*> local;
  };
  foobar2000_api* real_;
  DWORD thread_;
  foobar2000_client* client_ = nullptr;
  std::mutex mutex_;
  std::deque<Entry> classes_;  // a deque: entries never move, their addresses are the references
  service_ptr_t<service_base> manager_;
  service_ptr_t<service_base> play_callbacks_;
  service_ptr_t<service_base> playback_;
  service_ptr_t<service_base> library_;
  service_ptr_t<service_base> dsp_;
  service_ptr_t<service_base> callbacks_;
};

class Receiver : public ui_element_instance_callback_receiver {};

// What the whole process holds privately, and what it has in physical memory.
void note_memory(const char* when) {
  PROCESS_MEMORY_COUNTERS_EX counters = {};
  counters.cb = sizeof(counters);
  K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                          sizeof(counters));
  note("MEMORY %s: private %.2f MB, in physical memory %.2f MB", when,
       static_cast<double>(counters.PrivateUsage) / 1048576.0,
       static_cast<double>(counters.WorkingSetSize) / 1048576.0);
}

using GetInterface = foobar2000_client*(__cdecl*)(foobar2000_api*, HINSTANCE);

void run(std::wstring dll, int seconds, foobar2000_api* real) {
  note("host thread %lu; foobar2000's main window %p", GetCurrentThreadId(),
       static_cast<void*>(real->get_main_window()));
  wchar_t folder[MAX_PATH + 1] = {};
  GetTempPathW(MAX_PATH, folder);
  const std::wstring copy =
      std::wstring(folder) + L"foc-vis-copy-" + std::to_wstring(GetCurrentProcessId()) + L".dll";
  if (CopyFileW(dll.c_str(), copy.c_str(), FALSE) == 0) {
    note("cannot copy the component (error %lu)", GetLastError());
    return;
  }
  note_memory("before loading the copy");
  const HMODULE module = LoadLibraryW(copy.c_str());
  note_memory("copy loaded");
  if (module == nullptr) {
    note("cannot load the copy (error %lu)", GetLastError());
    return;
  }
  note("copy loaded at %p (the original, if loaded, is at %p)", static_cast<void*>(module),
       static_cast<void*>(GetModuleHandleW(dll.substr(dll.find_last_of(L"\\/") + 1).c_str())));
  const std::vector<Redirect> redirects = {
      {"USER32.dll", "SetTimer", reinterpret_cast<void*>(&hooked_set_timer)},
      {"USER32.dll", "KillTimer", reinterpret_cast<void*>(&hooked_kill_timer)},
      {"USER32.dll", "InvalidateRect", reinterpret_cast<void*>(&hooked_invalidate)},
      {"GDI32.dll", "SwapBuffers", reinterpret_cast<void*>(&hooked_swap)},
      {"KERNEL32.dll", "GetSystemTimeAsFileTime", reinterpret_cast<void*>(&hooked_wall_clock)},
      {"KERNEL32.dll", "QueryPerformanceCounter", reinterpret_cast<void*>(&hooked_counter)},
      {"KERNEL32.dll", "CreateTimerQueueTimer", reinterpret_cast<void*>(&hooked_queue_timer)},
      {"KERNEL32.dll", "WaitForSingleObject", reinterpret_cast<void*>(&hooked_wait_object)},
      {"KERNEL32.dll", "WaitForMultipleObjects", reinterpret_cast<void*>(&hooked_wait_many)},
      {"USER32.dll", "CreateWindowExW", reinterpret_cast<void*>(&hooked_create_window)},
      {"dxgi.dll", "CreateDXGIFactory2", reinterpret_cast<void*>(&hooked_create_factory)},
      {"d2d1.dll", "#1", reinterpret_cast<void*>(&hooked_d2d_factory)},
      {"d2d1.dll", "D2D1CreateFactory", reinterpret_cast<void*>(&hooked_d2d_factory)},
      {"dwmapi.dll", "DwmGetWindowAttribute", reinterpret_cast<void*>(&hooked_window_attribute)},
      {"USER32.dll", "IsWindowVisible", reinterpret_cast<void*>(&hooked_is_visible)},
      {"USER32.dll", "IsIconic", reinterpret_cast<void*>(&hooked_is_iconic)},
      {"d3d11.dll", "D3D11CreateDevice", reinterpret_cast<void*>(&hooked_create_device)},
      {"USER32.dll", "RegisterClassExW", reinterpret_cast<void*>(&hooked_register_class)},
      {"USER32.dll", "RegisterClassW", reinterpret_cast<void*>(&hooked_register_class_old)},
      {"MSVCP140.dll", "_Query_perf_counter", reinterpret_cast<void*>(&hooked_library_counter)},
      {"KERNEL32.dll", "SleepConditionVariableSRW", reinterpret_cast<void*>(&hooked_sleep_condition)}};
  redirect_imports(module, redirects);
  redirect_delayed_imports(module, redirects);
  const auto get_interface =
      reinterpret_cast<GetInterface>(GetProcAddress(module, "foobar2000_get_interface"));
  if (get_interface == nullptr) {
    note("the copy has no foobar2000_get_interface export");
    return;
  }
  static HostApi api(real, GetCurrentThreadId());
  foobar2000_client* client = get_interface(&api, module);
  api.set_client(client);
  note("copy's client version %u (ours is built for %u)", client->get_version(),
       static_cast<unsigned>(foobar2000_client::FOOBAR2000_CLIENT_VERSION));
  client->set_library_path(pfc::stringcvt::string_utf8_from_wide(copy.c_str()), "foc-vis-copy");
  client->services_init(true);

  // A component's own start-up routines (initquit). foobar2000 runs them for the
  // original; nobody runs them for the copy unless we do. Only on request: for a
  // large component (the whole Default UI) they would start far more than a visualiser.
  if (std::getenv("FOC_VIS_INIT") != nullptr) {
    // foobar2000 announces its start-up in stages; components hook their own set-up
    // to them. In foobar2000's order, with the start-up routines after the third.
    const auto announce = [client](t_uint32 stage) {
      unsigned heard = 0;
      for (service_factory_base* factory = client->get_service_list(); factory != nullptr;
           factory = factory->__internal__next) {
        if (factory->get_class_guid() != init_stage_callback::class_guid) {
          continue;
        }
        service_ptr_t<service_base> made;
        factory->instance_create(made);
        service_ptr_t<init_stage_callback> listener;
        if (made.is_valid() && made->service_query_t(listener)) {
          listener->on_init_stage(stage);
          ++heard;
        }
      }
      note("start-up stage %u announced to %u of the copy's listeners", stage, heard);
    };
    announce(init_stages::before_config_read);
    announce(init_stages::after_config_read);
    announce(init_stages::before_library_init);
    unsigned started = 0;
    for (service_factory_base* factory = client->get_service_list(); factory != nullptr;
         factory = factory->__internal__next) {
      if (factory->get_class_guid() != initquit::class_guid) {
        continue;
      }
      service_ptr_t<service_base> made;
      factory->instance_create(made);
      service_ptr_t<initquit> routine;
      if (made.is_valid() && made->service_query_t(routine)) {
        routine->on_init();
        ++started;
      }
    }
    note("ran %u of the copy's start-up routines", started);
    announce(init_stages::before_ui_init);
    announce(init_stages::after_ui_init);
    announce(init_stages::after_library_init);
  }

  service_ptr_t<ui_element> chosen;
  unsigned factories = 0;
  for (service_factory_base* factory = client->get_service_list(); factory != nullptr;
       factory = factory->__internal__next) {
    ++factories;
    if (factory->get_class_guid() != ui_element::class_guid) {
      continue;
    }
    service_ptr_t<service_base> instance;
    factory->instance_create(instance);
    service_ptr_t<ui_element> element;
    if (instance.is_valid() && instance->service_query_t(element)) {
      pfc::string8 name;
      element->get_name(name);
      note("the copy offers a UI element: \"%s\" (visualisation: %s)", name.c_str(),
           element->get_subclass() == ui_element_subclass_playback_visualisation ? "yes" : "no");
      const char* wanted = std::getenv("FOC_VIS_ELEMENT");
      const bool matches = wanted == nullptr || std::strstr(name.c_str(), wanted) != nullptr;
      if (chosen.is_empty() && matches &&
          (wanted != nullptr || element->get_subclass() == ui_element_subclass_playback_visualisation)) {
        chosen = element;
        note("  -> chosen");
      }
    }
  }
  note("the copy registered %u service factories", factories);
  if (chosen.is_empty()) {
    note("no UI element to show");
    return;
  }

  WNDCLASSW window_class = {};
  window_class.lpfnWndProc = DefWindowProcW;
  window_class.lpszClassName = L"FocVisHostProbe";
  window_class.hInstance = GetModuleHandleW(nullptr);
  window_class.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
  RegisterClassW(&window_class);
  int wide = 976;
  int high = 579;
  DWORD style = WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN;
  DWORD extended = 0;
  if (const char* size = std::getenv("FOC_VIS_SIZE");
      size != nullptr && std::sscanf(size, "%dx%d", &wide, &high) == 2) {
    style = WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN;  // no frame: the client area is exactly this size
    extended = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
  }
  const HWND window = CreateWindowExW(extended, window_class.lpszClassName, L"foc-vis-host", style, 40, 40,
                                      wide, high, nullptr, nullptr, window_class.hInstance, nullptr);
  if (std::getenv("FOC_VIS_TRANSPARENT") != nullptr) {
    // Fully transparent: still composed by Windows, never seen.
    SetWindowLongPtrW(window, GWL_EXSTYLE,
                      GetWindowLongPtrW(window, GWL_EXSTYLE) | WS_EX_LAYERED | WS_EX_TRANSPARENT);
    SetLayeredWindowAttributes(window, 0, 0, LWA_ALPHA);
    note("host window made fully transparent");
  }
  if (std::getenv("FOC_VIS_CLOAK") != nullptr) {
    BOOL cloak = TRUE;
    const HRESULT cloaked = DwmSetWindowAttribute(window, DWMWA_CLOAK, &cloak, sizeof(cloak));
    note("host window cloaked (not shown to the user): 0x%08lX", static_cast<unsigned long>(cloaked));
  }
  note("host window %p created", static_cast<void*>(window));

  Receiver receiver;
  ui_element_instance_ptr instance;
  try {
    instance = chosen->instantiate(window, chosen->get_default_configuration(),
                                   receiver.ui_element_instance_callback_get_ptr());
  } catch (const std::exception& error) {
    note("instantiate threw: %s", error.what());
  }
  if (instance.is_valid()) {
    RECT area = {};
    GetClientRect(window, &area);
    SetWindowPos(instance->get_wnd(), nullptr, 0, 0, area.right, area.bottom, SWP_NOZORDER | SWP_SHOWWINDOW);
    note("element window %p, %ldx%ld", static_cast<void*>(instance->get_wnd()), area.right, area.bottom);
  }

  note_memory("element created");
  if (const char* track = std::getenv("FOC_VIS_TRACK"); track != nullptr) {
    try {
      pfc::string8 location = "file://";
      location += track;
      metadb::get()->handle_create(g_track, make_playable_location(location, 0));
      unsigned told = 0;
      for (service_factory_base* factory = client->get_service_list(); factory != nullptr;
           factory = factory->__internal__next) {
        if (factory->get_class_guid() != play_callback_static::class_guid) {
          continue;
        }
        service_ptr_t<service_base> made;
        factory->instance_create(made);
        service_ptr_t<play_callback_static> listener;
        if (made.is_valid() && made->service_query_t(listener)) {
          note("telling one of the copy's own playback listeners (flags 0x%X)", listener->get_flags());
          listener->on_playback_starting(playback_control::track_command_play, false);
          listener->on_playback_new_track(g_track);
          note("  it returned");
          ++told;
        }
      }
      note("track handle %s; told %u of the copy's own playback listeners that it started",
           g_track.is_valid() ? "made" : "NOT made", told);
      for (play_callback* listener : g_registered_listeners) {
        listener->on_playback_starting(playback_control::track_command_play, false);
        listener->on_playback_new_track(g_track);
      }
      note("and %u listeners it registered with us", static_cast<unsigned>(g_registered_listeners.size()));
    } catch (const std::exception& error) {
      note("giving it a track threw: %s", error.what());
    }
  }
  if (g_step_mode && instance.is_valid()) {
    // Let it settle for a moment with ordinary messages, then take over.
    const auto settle = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (std::chrono::steady_clock::now() < settle) {
      run_queued_callbacks();
      MSG message;
      while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
      Sleep(5);
    }
    step_frames(instance->get_wnd(), seconds);
    note_memory("after stepping");
    note("after stepping: %u counter reads, %u queue timers", g_counter_reads.load(), g_queue_timers.load());
    note_waits("WaitForSingleObject", g_wait_object);
    note("  gated waits: %u", g_gated_waits.load());
    note_waits("SleepConditionVariableSRW", g_wait_condition);
    note_waits("WaitForMultipleObjects", g_wait_many);
    note("  time requests in total %u, on thread %lu", g_time_calls.load(), g_stream_thread.load());
    instance.release();
    DestroyWindow(window);
    note("done");
    return;
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  auto report = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < deadline) {
    MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT);
    run_queued_callbacks();
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    if (std::chrono::steady_clock::now() >= report) {
      report += std::chrono::seconds(2);
      note("so far: %u time requests, %u audio requests, %u spectrum requests (stream used on thread %lu)",
           g_time_calls.load(), g_chunk_calls.load(), g_spectrum_calls.load(), g_stream_thread.load());
    }
  }
  instance.release();
  DestroyWindow(window);
  note("done");
}

class Probe : public initquit {
 public:
  void on_init() override {
    // FOC_VIS_LIST=<file>: write every UI element's identifier and name there, and nothing else.
    if (const char* list = std::getenv("FOC_VIS_LIST"); list != nullptr) {
      if (FILE* out = std::fopen(list, "w"); out != nullptr) {
        service_enum_t<ui_element> all;
        service_ptr_t<ui_element> element;
        while (all.next(element)) {
          pfc::string8 name;
          element->get_name(name);
          std::fprintf(out, "%s %s %s\n", pfc::print_guid(element->get_guid()).get_ptr(),
                       element->get_subclass() == ui_element_subclass_playback_visualisation ? "vis" : "-",
                       name.c_str());
        }
        std::fclose(out);
      }
      return;
    }
    const char* dll = std::getenv("FOC_VIS_DLL");
    const char* log = std::getenv("FOC_VIS_LOG");
    if (dll == nullptr || log == nullptr) {
      return;
    }
    g_log = std::fopen(log, "w");
    if (const char* speed = std::getenv("FOC_VIS_SPEED"); speed != nullptr) {
      g_speed = std::atof(speed);
    }
    g_step_mode = std::getenv("FOC_VIS_STEP") != nullptr;
    g_gate_waits = std::getenv("FOC_VIS_GATE") != nullptr;
    if (const char* audio = std::getenv("FOC_VIS_AUDIO"); audio != nullptr) {
      load_wav(audio);
    }
    if (const char* dump = std::getenv("FOC_VIS_DUMP"); dump != nullptr) {
      g_dump = std::fopen(dump, "wb");
      const char* frames = std::getenv("FOC_VIS_DUMP_FRAMES");
      g_dump_wanted = frames != nullptr ? static_cast<unsigned>(std::atoi(frames)) : 360;
    }
    if (const char* record = std::getenv("FOC_VIS_RECORD"); record != nullptr) {
      g_record_file = pfc::stringcvt::string_wide_from_utf8(record).get_ptr();
    }
    note("clock speed %.2fx, step mode %s", g_speed, g_step_mode ? "on" : "off");
    const char* seconds = std::getenv("FOC_VIS_SECONDS");
    note("probe starting on foobar2000's main thread %lu", GetCurrentThreadId());
    std::thread(run, std::wstring(pfc::stringcvt::string_wide_from_utf8(dll).get_ptr()),
                seconds != nullptr ? std::atoi(seconds) : 15, g_foobar2000_api)
        .detach();
  }
  void on_quit() override {}
};

initquit_factory_t<Probe> g_probe;

}  // namespace

DECLARE_COMPONENT_VERSION("Visualiser host probe", "0.0.1",
                          "Experiment: a private second copy of a visualiser.");
VALIDATE_COMPONENT_FILENAME("foo_vis_host_probe.dll");
