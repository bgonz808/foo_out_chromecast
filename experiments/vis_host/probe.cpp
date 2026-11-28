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
double clock_now() {
  return g_speed * std::chrono::duration<double>(std::chrono::steady_clock::now() - g_started).count();
}

void fill_audio(audio_chunk& chunk, double offset, double length) {
  const auto samples = static_cast<size_t>((std::max)(1.0, length * kRate));
  chunk.set_srate(kRate);
  chunk.set_channels(2);
  chunk.set_data_size(samples * 2);
  audio_sample* data = chunk.get_data();
  for (size_t index = 0; index < samples; ++index) {
    const double time = offset + static_cast<double>(index) / kRate;
    const double sweep = 600.0 + 400.0 * std::sin(2 * kPi * 0.2 * time);
    const double value = 0.5 * std::sin(2 * kPi * 220.0 * time) * (0.5 + 0.5 * std::sin(2 * kPi * 0.5 * time)) +
                         0.3 * std::sin(2 * kPi * sweep * time);
    data[index * 2] = static_cast<audio_sample>(value);
    data[index * 2 + 1] = static_cast<audio_sample>(value);
  }
  chunk.set_sample_count(samples);
}

void fill_spectrum(audio_chunk& chunk, double offset, unsigned fft_size) {
  const size_t bins = fft_size >= 2 ? fft_size / 2 : 1;
  chunk.set_srate(kRate);
  chunk.set_channels(2);
  chunk.set_data_size(bins * 2);
  audio_sample* data = chunk.get_data();
  const double centre = static_cast<double>(bins) * (0.12 + 0.08 * std::sin(2 * kPi * 0.25 * offset));
  for (size_t bin = 0; bin < bins; ++bin) {
    const double distance = (static_cast<double>(bin) - centre) / (static_cast<double>(bins) / 60.0);
    const auto value = static_cast<audio_sample>(std::exp(-distance * distance));
    data[bin * 2] = value;
    data[bin * 2 + 1] = value;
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
  void set_channel_mode(t_uint32 mode) override { note("set_channel_mode(%u)", mode); }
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
class FakePlayCallbacks : public play_callback_manager_v2 {
 public:
  void register_callback(play_callback* callback, unsigned flags, bool forward_status) override {
    note("register_callback(%p, flags 0x%X, forward status %d) on thread %lu  <-- answered by us",
         static_cast<void*>(callback), flags, forward_status ? 1 : 0, GetCurrentThreadId());
  }
  void unregister_callback(play_callback* callback) override {
    note("unregister_callback(%p)", static_cast<void*>(callback));
  }
  void set_callback_merit(play_callback* callback, fb2k::callback_merit_t /*merit*/) override {
    note("set_callback_merit(%p)", static_cast<void*>(callback));
  }
};

// Playback state for the copy: what OUR stream is doing ("playing", at our clock),
// not what the main player is doing. The real service is main-thread only.
class FakePlayback : public playback_control_v4 {
 public:
  bool get_now_playing(metadb_handle_ptr& /*out*/) override { return false; }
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
  const HMODULE module = LoadLibraryW(copy.c_str());
  if (module == nullptr) {
    note("cannot load the copy (error %lu)", GetLastError());
    return;
  }
  note("copy loaded at %p (the original, if loaded, is at %p)", static_cast<void*>(module),
       static_cast<void*>(GetModuleHandleW(dll.substr(dll.find_last_of(L"\\/") + 1).c_str())));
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
      if (chosen.is_empty() && matches && element->get_subclass() == ui_element_subclass_playback_visualisation) {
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
    note("clock speed %.2fx", g_speed);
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
