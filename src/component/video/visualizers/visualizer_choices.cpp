#include "visualizer_choices.h"

#include <SDK/configStore.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "component/video/video_settings.h"
#include "core/sync.h"

namespace foc::visualizers {

namespace {

constexpr const char* kPrefix = "foo_out_chromecast.visualizer.";
constexpr const char* kPreferFpsKey = "foo_out_chromecast.picture_prefer_fps";

std::string key_of(const GUID& element, std::string_view what) {
  return std::string(kPrefix) + pfc::print_guid(element).c_str() + "." + std::string(what);
}

// The module whose code implements `object` (its first word points into that code).
HMODULE module_of(const void* object) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  const void* const code = *reinterpret_cast<const void* const*>(object);
  HMODULE module = nullptr;
  if (GetModuleHandleExW(
          GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          static_cast<LPCWSTR>(code), &module) == 0) {
    return nullptr;
  }
  return module;
}

std::string lower_stem(const std::wstring& path) {
  const std::wstring stem = std::filesystem::path(path).stem().wstring();
  std::string name;
  name.reserve(stem.size());
  for (const wchar_t letter : stem) {
    // (A to Z by hand, as the guard does: DLL names are ASCII in practice; anything else kept as is.)
    constexpr wchar_t kPastAscii = 0x80;
    const wchar_t lower =
        letter >= L'A' && letter <= L'Z' ? static_cast<wchar_t>(letter - L'A' + L'a') : letter;
    name.push_back(lower < kPastAscii ? static_cast<char>(lower) : '?');
  }
  return name;
}

std::string find_component(const GUID& element) {
  constexpr DWORD kLongestPath = 32768;
  service_enum_t<ui_element> all;
  service_ptr_t<ui_element> candidate;
  while (all.next(candidate)) {
    if (candidate->get_guid() != element) {
      continue;
    }
    HMODULE module = module_of(candidate.get_ptr());
    if (module == nullptr) {
      return {};
    }
    std::wstring path(kLongestPath, L'\0');
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    path.resize(length);
    return lower_stem(path);
  }
  return {};
}

std::atomic<std::uint64_t> g_places_saved{0};  // see places_saved

// A visualizer's own place into the layout.
void lay(Place place, layout::LayoutChoice& choice) noexcept {
  if (place != Place::AsLayout) {
    choice.visual_place =
        place == Place::Whole ? video::layout::VisualPlace::Whole : video::layout::VisualPlace::Own;
  }
}

}  // namespace

std::string component_of(const GUID& element) {
  // (Found once a process for each element: as many as are installed.)
  static Mutex mutex;
  static std::vector<std::pair<GUID, std::string>> found;
  const auto known = [&element](const std::pair<GUID, std::string>& entry) { return entry.first == element; };
  {
    const MutexLock lock(mutex);
    if (const auto entry = std::ranges::find_if(found, known); entry != found.end()) {
      return entry->second;
    }
  }
  std::string component = find_component(element);
  const MutexLock lock(mutex);
  if (const auto entry = std::ranges::find_if(found, known); entry != found.end()) {
    return entry->second;
  }
  found.emplace_back(element, component);
  return component;
}

Choices defaults_for(std::string_view component) noexcept {
  Choices choices{.speed = video::default_speed(component), .size = video::VisualizerSize::Auto};
  choices.place = video::whole_by_default(component) ? Place::Whole : Place::AsLayout;
  return choices;
}

Choices choices_for(const GUID& element, std::string_view component) {
  Choices choices = defaults_for(component);
  const auto store = fb2k::configStore::get();
  const std::int64_t speed = store->getConfigInt(key_of(element, "speed").c_str(), -1);
  const std::int64_t size = store->getConfigInt(key_of(element, "size").c_str(), -1);
  constexpr std::int64_t kMostFps = 240;
  choices.fps_target = static_cast<std::uint32_t>(
      std::clamp<std::int64_t>(store->getConfigInt(key_of(element, "fps").c_str(), 0), 0, kMostFps));
  choices.disabled = store->getConfigInt(key_of(element, "disabled").c_str(), 0) != 0;
  if (video::valid_speed(speed)) {
    choices.speed = static_cast<video::VisualizerSpeed>(speed);
  }
  if (video::valid_size(size)) {
    choices.size = static_cast<video::VisualizerSize>(size);
  }
  choices.place = static_cast<Place>(std::clamp<std::int64_t>(
      store->getConfigInt(key_of(element, "place").c_str(), static_cast<std::int64_t>(choices.place)), 0,
      static_cast<std::int64_t>(Place::Whole)));
  return choices;
}

void save_choices(const GUID& element, const Choices& choices) {
  const auto store = fb2k::configStore::get();
  store->setConfigInt(key_of(element, "speed").c_str(), static_cast<std::int64_t>(choices.speed));
  store->setConfigInt(key_of(element, "size").c_str(), static_cast<std::int64_t>(choices.size));
  store->setConfigInt(key_of(element, "fps").c_str(), static_cast<std::int64_t>(choices.fps_target));
  store->setConfigInt(key_of(element, "disabled").c_str(), choices.disabled ? 1 : 0);
  store->setConfigInt(key_of(element, "place").c_str(), static_cast<std::int64_t>(choices.place));
  g_places_saved.fetch_add(1);
}

std::uint64_t places_saved() noexcept {
  return g_places_saved.load();
}

layout::LayoutChoice layout_for(const GUID& element) {
  layout::LayoutChoice choice = layout::layout_choice();
  if (element != pfc::guid_null) {
    lay(choices_for(element, component_of(element)).place, choice);
  }
  return choice;
}

settings::PictureSpeed speed_of(video::VisualizerSpeed speed, settings::PictureSpeed codec) noexcept {
  switch (speed) {
    case video::VisualizerSpeed::Faster:
      return settings::PictureSpeed::Faster;
    case video::VisualizerSpeed::Balanced:
      return settings::PictureSpeed::Balanced;
    case video::VisualizerSpeed::Better:
      return settings::PictureSpeed::Better;
    case video::VisualizerSpeed::AsCodec:
      break;
  }
  return codec;
}

void apply_to(const GUID& element, settings::PictureFormat& format) {
  if (element == pfc::guid_null) {
    return;
  }
  const Choices choices = choices_for(element, component_of(element));
  format.speed = speed_of(choices.speed, format.speed);
  format.draw_budget_kpx = video::budget_kilopixels(choices.size);
  format.draw_fps = choices.fps_target;
  format.draw_smaller = choices.size == video::VisualizerSize::Auto;
  format.prefer_fps = prefer_fps();
  lay(choices.place, format.layout_choice);
}

bool prefer_fps() {
  return fb2k::configStore::get()->getConfigBool(kPreferFpsKey, true);
}

void set_prefer_fps(bool fps) {
  fb2k::configStore::get()->setConfigBool(kPreferFpsKey, fps);
}

bool disabled(const GUID& element) {
  return element != pfc::guid_null &&
         fb2k::configStore::get()->getConfigInt(key_of(element, "disabled").c_str(), 0) != 0;
}

GUID in_use() {
  const GUID chosen = fb2k::configStore::get()->getConfigGUID(video_settings::kVisualiserKey);
  if (chosen != pfc::guid_null) {
    return chosen;
  }
  service_ptr_t<ui_element> spectrum;
  return ui_element::g_find(spectrum, kSpectrum) ? kSpectrum : pfc::guid_null;
}

void save_summary(const GUID& element, const video::VisualizerSummary& summary) {
  // (On foobar2000's main thread: the configuration is written there, as everywhere else.)
  fb2k::inMainThread([key = key_of(element, "last"), text = video::summary_text(summary)] {
    fb2k::configStore::get()->setConfigString(key.c_str(), text.c_str());
  });
}

std::optional<video::VisualizerSummary> last_summary(const GUID& element) {
  const fb2k::stringRef text = fb2k::configStore::get()->getConfigString(key_of(element, "last").c_str(), "");
  return video::summary_from(text->c_str());
}

}  // namespace foc::visualizers
