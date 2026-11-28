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

std::string text_of(const GUID& guid) { return pfc::print_guid(guid).get_ptr(); }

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
std::atomic<double> g_virtual_time{0.0};
double clock_now() {
  if (g_step_mode) {
    return g_virtual_time.load();
  }
  return g_speed * std::chrono::duration<double>(std::chrono::steady_clock::now() - g_started).count();
}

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

BOOL WINAPI hooked_swap(HDC context) {
  ++g_swaps;
  return SwapBuffers(context);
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
  return base + static_cast<long long>(g_virtual_time.load() * static_cast<double>(frequency));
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

BOOL WINAPI hooked_queue_timer(PHANDLE timer, HANDLE queue, WAITORTIMERCALLBACK callback, PVOID parameter, DWORD due,
                               DWORD period, ULONG flags) {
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
    return woke == WAIT_OBJECT_0 ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
  }
  return WaitForSingleObject(handle, timeout);
}

BOOL WINAPI hooked_sleep_condition(PCONDITION_VARIABLE condition, PSRWLOCK lock, DWORD timeout, ULONG flags) {
  tally(g_wait_condition, timeout);
  return SleepConditionVariableSRW(condition, lock, timeout, flags);
}

void note_waits(const char* name, const WaitTally& from) {
  note("  %s: %u endless waits, %u timed waits (last timeout %lu ms, on thread %lu)", name, from.endless.load(),
       from.timed.load(), from.last_timeout.load(), from.last_thread.load());
}

HWND WINAPI hooked_create_window(DWORD extended, LPCWSTR class_name, LPCWSTR title, DWORD style, int x, int y,
                                 int width, int height, HWND parent, HMENU menu, HINSTANCE instance, LPVOID parameter) {
  const HWND window =
      CreateWindowExW(extended, class_name, title, style, x, y, width, height, parent, menu, instance, parameter);
  const DWORD error = GetLastError();
  const bool is_atom = (reinterpret_cast<ULONG_PTR>(class_name) >> 16) == 0;
  const std::string name =
      is_atom ? "atom " + std::to_string(reinterpret_cast<ULONG_PTR>(class_name))
              : std::string(pfc::stringcvt::string_utf8_from_wide(class_name).get_ptr());
  note("CreateWindowEx(class \"%s\", module %p) -> %p%s", name.c_str(), static_cast<void*>(instance),
       static_cast<void*>(window), window == nullptr ? ("  FAILED, error " + std::to_string(error)).c_str() : "");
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
  note("RegisterClass(module %p) -> atom %u", static_cast<void*>(description->hInstance), static_cast<unsigned>(atom));
  return atom;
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

// Reads the window's picture into memory and returns a checksum of it; the picture
// itself is kept in `pixels` (32-bit, top-down).
bool g_read_by_copy = false;  // BitBlt from the window instead of PrintWindow
unsigned read_picture(HWND window, int width, int height, std::vector<unsigned>& pixels, HDC memory, HBITMAP bitmap) {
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
  g_read_by_copy = std::getenv("FOC_VIS_BITBLT") != nullptr;
  double read_seconds = 0.0;

  unsigned steps = 0;
  unsigned changed = 0;
  unsigned previous = 0;
  const unsigned time_before = g_time_calls.load();
  const auto started = std::chrono::steady_clock::now();
  const auto deadline = started + std::chrono::seconds(seconds);
  while (std::chrono::steady_clock::now() < deadline) {
    g_virtual_time.store(static_cast<double>(steps) / 60.0);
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
      // A drawing thread of the copy's own: let it take one turn, and wait until it
      // is back at its pacing wait (or has asked for the time, for a slow one).
      const unsigned waits_before = g_gated_waits.load();
      SetEvent(g_step_event);
      for (int spin = 0; spin < 2000 && g_gated_waits.load() == waits_before; ++spin) {
        Sleep(0);
      }
    }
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
  note("STEP RESULT: %u frames in %.2f s = %.0f frames/s, i.e. %.2fx real time at 60 fps; picture read back: %s; "
       "%u of them differed from the one before",
       steps, wall, steps / wall, steps / wall / 60.0, read_back ? "yes" : "no", changed);
  note("  read-back by %s: %.2f ms per frame of %dx%d", g_read_by_copy ? "BitBlt" : "PrintWindow",
       steps > 0 ? read_seconds * 1000.0 / steps : 0.0, width, height);
  note("  per frame: %.2f time requests; in total %u invalidations, %u buffer swaps, %u timers held",
       steps > 0 ? static_cast<double>(g_time_calls.load() - time_before) / steps : 0.0, g_invalidations.load(),
       g_swaps.load(), static_cast<unsigned>(g_timers.size()));
  DeleteObject(bitmap);
  DeleteDC(memory);
}


std::atomic<unsigned> g_channels{2};
void fill_audio(audio_chunk& chunk, double offset, double length) {
  const unsigned channels = g_channels.load();
  const auto samples = static_cast<size_t>((std::max)(1.0, length * kRate));
  chunk.set_srate(kRate);
  chunk.set_channels(channels);
  chunk.set_data_size(samples * channels);
  audio_sample* data = chunk.get_data();
  for (size_t index = 0; index < samples; ++index) {
    const double time = offset + static_cast<double>(index) / kRate;
    const double sweep = 600.0 + 400.0 * std::sin(2 * kPi * 0.2 * time);
    const double value = 0.5 * std::sin(2 * kPi * 220.0 * time) * (0.5 + 0.5 * std::sin(2 * kPi * 0.5 * time)) +
                         0.3 * std::sin(2 * kPi * sweep * time);
    for (unsigned channel = 0; channel < channels; ++channel) {
      data[index * channels + channel] = static_cast<audio_sample>(value);
    }
  }
  chunk.set_sample_count(samples);
}

void fill_spectrum(audio_chunk& chunk, double offset, unsigned fft_size) {
  const unsigned channels = g_channels.load();
  const size_t bins = fft_size >= 2 ? fft_size / 2 : 1;
  chunk.set_srate(kRate);
  chunk.set_channels(channels);
  chunk.set_data_size(bins * channels);
  audio_sample* data = chunk.get_data();
  const double centre = static_cast<double>(bins) * (0.12 + 0.08 * std::sin(2 * kPi * 0.25 * offset));
  for (size_t bin = 0; bin < bins; ++bin) {
    const double distance = (static_cast<double>(bin) - centre) / (static_cast<double>(bins) / 60.0);
    const auto value = static_cast<audio_sample>(std::exp(-distance * distance));
    for (unsigned channel = 0; channel < channels; ++channel) {
      data[bin * channels + channel] = value;
    }
  }
  chunk.set_sample_count(bins);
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
      note("first get_chunk_absolute(offset %.3f, length %.4f) on thread %lu", offset, length, GetCurrentThreadId());
    }
    fill_audio(chunk, offset, length);
    return true;
  }
  bool get_spectrum_absolute(audio_chunk& chunk, double offset, unsigned fft_size) override {
    if (g_spectrum_calls.fetch_add(1) == 0) {
      note("first get_spectrum_absolute(offset %.3f, fft %u) on thread %lu", offset, fft_size, GetCurrentThreadId());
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
  void chunk_to_spectrum(audio_chunk const& chunk, audio_chunk& spectrum, double centre_offset) override {
    fill_spectrum(spectrum, centre_offset, static_cast<unsigned>(chunk.get_sample_count()));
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

// What the private copy sees as "foobar2000".
class HostApi : public foobar2000_api {
 public:
  HostApi(foobar2000_api* real, DWORD thread) : real_(real), thread_(thread) {
    manager_ = new service_impl_t<FakeManager>();
    play_callbacks_ = new service_impl_t<FakePlayCallbacks>();
    playback_ = new service_impl_t<FakePlayback>();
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
         static_cast<unsigned>(real_->service_enum_get_count(entry.real)), static_cast<unsigned>(entry.local.size()),
         GetCurrentThreadId());
    return &entry;
  }
  t_size service_enum_get_count(service_class_ref reference) override {
    const Entry& entry = *static_cast<const Entry*>(reference);
    if (entry.guid == visualisation_manager::class_guid || entry.guid == play_callback_manager::class_guid ||
        entry.guid == playback_control::class_guid) {
      return 1;
    }
    return real_->service_enum_get_count(entry.real) + entry.local.size();
  }
  bool service_enum_create(service_ptr_t<service_base>& out, service_class_ref reference, t_size index) override {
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
};

class Receiver : public ui_element_instance_callback_receiver {};

// What the whole process holds privately, and what it has in physical memory.
void note_memory(const char* when) {
  PROCESS_MEMORY_COUNTERS_EX counters = {};
  counters.cb = sizeof(counters);
  K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters));
  note("MEMORY %s: private %.2f MB, in physical memory %.2f MB", when,
       static_cast<double>(counters.PrivateUsage) / 1048576.0, static_cast<double>(counters.WorkingSetSize) / 1048576.0);
}

using GetInterface = foobar2000_client*(__cdecl*)(foobar2000_api*, HINSTANCE);

void run(std::wstring dll, int seconds, foobar2000_api* real) {
  note("host thread %lu; foobar2000's main window %p", GetCurrentThreadId(), static_cast<void*>(real->get_main_window()));
  wchar_t folder[MAX_PATH + 1] = {};
  GetTempPathW(MAX_PATH, folder);
  const std::wstring copy = std::wstring(folder) + L"foc-vis-copy-" + std::to_wstring(GetCurrentProcessId()) + L".dll";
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
  redirect_imports(module, {{"USER32.dll", "SetTimer", reinterpret_cast<void*>(&hooked_set_timer)},
                            {"USER32.dll", "KillTimer", reinterpret_cast<void*>(&hooked_kill_timer)},
                            {"USER32.dll", "InvalidateRect", reinterpret_cast<void*>(&hooked_invalidate)},
                            {"GDI32.dll", "SwapBuffers", reinterpret_cast<void*>(&hooked_swap)},
                            {"KERNEL32.dll", "QueryPerformanceCounter", reinterpret_cast<void*>(&hooked_counter)},
                            {"KERNEL32.dll", "CreateTimerQueueTimer", reinterpret_cast<void*>(&hooked_queue_timer)},
                            {"KERNEL32.dll", "WaitForSingleObject", reinterpret_cast<void*>(&hooked_wait_object)},
                            {"USER32.dll", "CreateWindowExW", reinterpret_cast<void*>(&hooked_create_window)},
                            {"USER32.dll", "RegisterClassExW", reinterpret_cast<void*>(&hooked_register_class)},
                            {"USER32.dll", "RegisterClassW", reinterpret_cast<void*>(&hooked_register_class_old)},
                            {"MSVCP140.dll", "_Query_perf_counter", reinterpret_cast<void*>(&hooked_library_counter)},
                            {"KERNEL32.dll", "SleepConditionVariableSRW",
                             reinterpret_cast<void*>(&hooked_sleep_condition)}});
  const auto get_interface = reinterpret_cast<GetInterface>(GetProcAddress(module, "foobar2000_get_interface"));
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
  const HWND window =
      CreateWindowExW(0, window_class.lpszClassName, L"foc-vis-host", WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN,
                      120, 120, 976, 579, nullptr, nullptr, window_class.hInstance, nullptr);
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
      note("track handle %s; told %u of the copy's own playback listeners that it started", g_track.is_valid() ? "made" : "NOT made", told);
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
    instance.release();
    DestroyWindow(window);
    note("done");
    return;
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  auto report = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < deadline) {
    MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT);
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

DECLARE_COMPONENT_VERSION("Visualiser host probe", "0.0.1", "Experiment: a private second copy of a visualiser.");
VALIDATE_COMPONENT_FILENAME("foo_vis_host_probe.dll");
