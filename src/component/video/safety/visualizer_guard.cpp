#include "visualizer_guard.h"

#include <SDK/foobar2000.h>

#include <SDK/configStore.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "component/video/video_board.h"
#include "core/log.h"
#include "core/sync.h"
#include "core/video/host/copy_names.h"
#include "foc_version.h"

namespace foc::visualizer_guard {
namespace {

namespace fs = std::filesystem;

constexpr const char* kCheckedKey = "foo_out_chromecast.video.crashes_checked";  // newest report looked at
constexpr const char* kBlockedPrefix = "foo_out_chromecast.video.blocked.";
constexpr std::size_t kRecordsKept = 200;

std::string utf8(const std::wstring& text) {
  return pfc::stringcvt::string_utf8_from_wide(text.c_str()).get_ptr();
}

std::wstring wide(const char* text) {
  return pfc::stringcvt::string_wide_from_utf8(text).get_ptr();
}

// foobar2000's profile folder ("file://C:\..." as foobar2000 gives it).
fs::path profile_folder() {
  std::string path = core_api::get_profile_path();
  constexpr std::string_view kScheme = "file://";
  if (path.starts_with(kScheme)) {
    path.erase(0, kScheme.size());
  }
  return {wide(path.c_str())};
}

fs::path our_folder() {
  fs::path folder = profile_folder() / L"foo_out_chromecast";
  CreateDirectoryW(folder.c_str(), nullptr);  // (fails harmlessly when it exists)
  return folder;
}

fs::path records_file() {
  return our_folder() / L"visualizer-copies.txt";
}

// When a file was last written, in Windows' 100 ns units.
std::int64_t ticks(const FILETIME& when) {
  constexpr unsigned kHalf = 32;
  return static_cast<std::int64_t>((static_cast<std::uint64_t>(when.dwHighDateTime) << kHalf) |
                                   when.dwLowDateTime);
}

// A component's version as it is on disk: its size and when it was written.
std::string stamp_of(const std::wstring& original) {
  constexpr unsigned kHalf = 32;
  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (GetFileAttributesExW(original.c_str(), GetFileExInfoStandard, &data) == 0) {
    return {};
  }
  const std::uint64_t size = (static_cast<std::uint64_t>(data.nFileSizeHigh) << kHalf) | data.nFileSizeLow;
  return std::to_string(size) + ":" + std::to_string(ticks(data.ftLastWriteTime));
}

std::string name_of(const std::wstring& original) {
  std::string name = utf8(fs::path(original).stem().wstring());
  // (A to Z by hand, not by the C runtime: it is Windows' own now, shared with the whole
  // player, and what counts as a letter there is the player's locale to say.)
  std::ranges::transform(name, name.begin(), [](char letter) {
    return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter - 'A' + 'a') : letter;
  });
  return name;
}

struct Record {
  std::string component;  // its DLL's name, lower case, without ".dll"
  std::string stamp;
  std::string version;  // of this component, when the copy was made
};

// A line of the records that says what a component's elements are hosted at from then on
// (note_settings): its first field this mark and the component's name.
constexpr char kSettingsMark = '@';

std::vector<std::string> fields_of(const std::string& line) {
  std::vector<std::string> fields;
  std::istringstream stream(line);
  for (std::string field; std::getline(stream, field, '\t');) {
    fields.push_back(field);
  }
  return fields;
}

// The records: the copies (by copy), and the settings last noted for each component.
void read_records(std::map<std::string, Record>& copies, std::map<std::string, std::string>& settings) {
  constexpr std::size_t kFields = 4;
  constexpr std::size_t kSettingsFields = 2;
  std::ifstream file(records_file());
  for (std::string line; std::getline(file, line);) {
    const std::vector<std::string> fields = fields_of(line);
    if (fields.size() >= kSettingsFields && !fields[0].empty() && fields[0][0] == kSettingsMark) {
      settings[fields[0].substr(1)] = fields[1];
    } else if (fields.size() >= kFields) {
      copies[fields[0]] = Record{.component = fields[1], .stamp = fields[2], .version = fields[3]};
    }
  }
}

// A line appended to the records, written through to the disk: the copy may take
// foobar2000 down the next moment.
void append_record(const std::string& line) {
  HANDLE file = CreateFileW(records_file().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  DWORD written = 0;
  WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
  FlushFileBuffers(file);
  CloseHandle(file);
}

// What is kept of a component's crashes (kBlockedPrefix + its name): the version of it and
// of us, the settings, how many crashes there, the last report, and - for a hold - the
// count of turns of the picture's switch then and when it began (seconds since 1970).
struct Crashes {
  std::string stamp;
  std::string version;
  std::string settings;
  std::uint64_t count = 0;
  std::string report;
  std::uint64_t turns = 0;
  std::uint64_t held_at = 0;
};

std::uint64_t number_in(const std::string& text) {
  constexpr std::uint64_t kBase = 10;
  std::uint64_t value = 0;
  for (const char digit : text) {
    if (digit < '0' || digit > '9') {
      return 0;
    }
    value = (value * kBase) + static_cast<std::uint64_t>(digit - '0');
  }
  return value;
}

Crashes crashes_of(const std::string& component) {
  constexpr std::size_t kFields = 7;
  const fb2k::stringRef stored =
      fb2k::configStore::get()->getConfigString((std::string(kBlockedPrefix) + component).c_str(), "");
  const std::vector<std::string> fields = fields_of(stored->c_str());
  if (fields.size() < kFields) {
    return {};  // none (or one kept by a version before the settings counted: another try)
  }
  return Crashes{.stamp = fields[0],
                 .version = fields[1],
                 .settings = fields[2],
                 .count = number_in(fields[3]),
                 .report = fields[4],
                 .turns = number_in(fields[5]),
                 .held_at = number_in(fields[6])};
}

// The picture's switch's turns (video_settings.h's kSendPictureTurnsKey): turned off and
// on, a hold ends.
std::uint64_t switch_turns() {
  return static_cast<std::uint64_t>(std::max<std::int64_t>(
      0, fb2k::configStore::get()->getConfigInt("foo_out_chromecast.video.send_picture_turns", 0)));
}

std::uint64_t seconds_now() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
          .count());
}

// Crashes at these settings, at this version of it and of us, before it is held there; and
// for how long at most.
constexpr std::uint64_t kCrashesToHold = 2;
constexpr std::uint64_t kHoldSeconds = 24ULL * 60 * 60;

// Only the newest lines are kept.
void prune_records() {
  std::vector<std::string> lines;
  {
    std::ifstream file(records_file());
    for (std::string line; std::getline(file, line);) {
      lines.push_back(line);
    }
  }
  if (lines.size() <= kRecordsKept) {
    return;
  }
  std::ofstream file(records_file(), std::ios::trunc);
  for (auto line = lines.end() - static_cast<std::ptrdiff_t>(kRecordsKept); line != lines.end(); ++line) {
    file << *line << '\n';
  }
}

std::string read_text(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// The copies whose code is in a crash report's stack.
std::set<std::string> copies_in(const std::string& report) {
  std::set<std::string> found;
  const std::size_t stack = report.find("Stack dump analysis");
  if (stack == std::string::npos) {
    return found;
  }
  return video::copy_names_in(std::string_view(report).substr(stack));
}

// Keeps a crash report and its minidump in our folder.
void keep(const fs::path& report, const std::string& component) {
  const fs::path folder = our_folder() / L"crashes";
  CreateDirectoryW(folder.c_str(), nullptr);
  const std::wstring kept = wide(component.c_str()) + L"-" + report.stem().wstring();
  CopyFileW(report.c_str(), (folder / (kept + L".txt")).c_str(), FALSE);
  fs::path dump = report;
  dump.replace_extension(L".dmp");
  CopyFileW(dump.c_str(), (folder / (kept + L".dmp")).c_str(), FALSE);
}

// Our copies of crash reports (keep()) kept to the newest few - each with its minidump, tens of
// MB at times: without a bound the folder only grows. foobar2000's own reports are its own:
// never touched.
void prune_kept() {
  constexpr std::size_t kKept = 20;
  const fs::path folder = our_folder() / L"crashes";
  std::vector<std::pair<std::int64_t, fs::path>> reports;
  WIN32_FIND_DATAW entry{};
  HANDLE search = FindFirstFileW((folder / L"*.txt").c_str(), &entry);
  for (bool more = search != INVALID_HANDLE_VALUE; more; more = FindNextFileW(search, &entry) != 0) {
    reports.emplace_back(ticks(entry.ftLastWriteTime), folder / static_cast<const wchar_t*>(entry.cFileName));
  }
  if (search != INVALID_HANDLE_VALUE) {
    FindClose(search);
  }
  if (reports.size() <= kKept) {
    return;
  }
  std::ranges::sort(reports, [](const auto& one, const auto& other) { return one.first > other.first; });
  for (auto report = reports.begin() + static_cast<std::ptrdiff_t>(kKept); report != reports.end();
       ++report) {
    fs::path dump = report->second;
    dump.replace_extension(L".dmp");
    DeleteFileW(report->second.c_str());
    DeleteFileW(dump.c_str());
  }
}

// A crash through a copy of `record`'s component, hosted at `settings`: counted - again at the
// same settings and versions, or anew - kept, and told.
void count_crash(const Record& record, const std::string& settings, const fs::path& report) {
  const Crashes before = crashes_of(record.component);
  const bool again =
      before.stamp == record.stamp && before.version == record.version && before.settings == settings;
  const std::uint64_t count = again ? before.count + 1 : 1;
  const std::string name = utf8(report.stem().wstring());
  fb2k::configStore::get()->setConfigString(
      (std::string(kBlockedPrefix) + record.component).c_str(),
      std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}", record.stamp, record.version, settings, count, name,
                  switch_turns(), seconds_now())
          .c_str());
  keep(report, record.component);
  const std::string where = settings.empty() ? std::string() : std::format(" at {}", settings);
  const std::string told =
      count >= kCrashesToHold
          ? std::format(
                "{} crashed foobar2000 again while cast{} ({}); paused{} for a day, or until the picture "
                "is turned off and on",
                record.component, where, name, where)
          : std::format(
                "{} crashed foobar2000 while cast{} ({}); cast as before - a second crash{} pauses it "
                "there for a day",
                record.component, where, name, where);
  log(LogLevel::Error, "{}. Report kept in {}", told, utf8((our_folder() / L"crashes").wstring()));
  VideoBoard::instance().add_event(
      std::format("{}{}", count >= kCrashesToHold ? "Visualizer paused: " : "Visualizer crash: ", told));
}

// The crash reports written since the last look; a crash that ran through a copy blocks
// the copy's component (at that version of it, and of us).
void check_crashes() {
  const fs::path reports = profile_folder() / L"crash reports";
  const std::int64_t checked = fb2k::configStore::get()->getConfigInt(kCheckedKey, 0);
  std::int64_t newest = checked;
  std::vector<fs::path> fresh;
  WIN32_FIND_DATAW found{};
  HANDLE search = FindFirstFileW((reports / L"failure_*.txt").c_str(), &found);
  for (bool more = search != INVALID_HANDLE_VALUE; more; more = FindNextFileW(search, &found) != 0) {
    const std::int64_t written = ticks(found.ftLastWriteTime);
    newest = std::max(newest, written);
    if (checked != 0 && written > checked) {
      fresh.push_back(reports / static_cast<const wchar_t*>(found.cFileName));
    }
  }
  if (search != INVALID_HANDLE_VALUE) {
    FindClose(search);
  }
  // The first time: what came before is not ours to judge (no records then).
  fb2k::configStore::get()->setConfigInt(kCheckedKey, newest != 0 ? newest : 1);
  if (!fresh.empty()) {
    std::map<std::string, Record> copies;
    std::map<std::string, std::string> settings;
    read_records(copies, settings);
    for (const fs::path& report : fresh) {
      for (const std::string& copy : copies_in(read_text(report))) {
        if (const auto record = copies.find(copy); record != copies.end()) {
          const auto noted = settings.find(record->second.component);
          count_crash(record->second, noted != settings.end() ? noted->second : std::string(), report);
        }
      }
    }
  }
  prune_records();
  prune_kept();
}

// The SDK's service classes and registration macros expand to code this project's
// lint rules would reject.
// NOLINTBEGIN
class CrashCheck : public initquit {
 public:
  void on_init() override {
    try {
      check_crashes();
    } catch (const std::exception& error) {
      log(LogLevel::Warning, "visualizer crash check: {}", error.what());
    }
  }
  void on_quit() override {}
};

initquit_factory_t<CrashCheck> g_crash_check;
// NOLINTEND

}  // namespace

void note_copy(const std::wstring& copy_file, const std::wstring& original) {
  append_record(utf8(fs::path(copy_file).stem().wstring()) + "\t" + name_of(original) + "\t" +
                stamp_of(original) + "\t" + FOC_VERSION_STRING + "\n");
}

void note_settings(const std::wstring& original, const std::string& settings) {
  // (Only a change is written: the last settings noted for each component, this run.)
  static Mutex mutex;
  static std::map<std::string, std::string> noted;
  const std::string component = name_of(original);
  {
    const MutexLock lock(mutex);
    std::string& last = noted[component];
    if (last == settings) {
      return;
    }
    last = settings;
  }
  append_record(std::string(1, kSettingsMark) + component + "\t" + settings + "\n");
}

std::optional<std::string> blocked(const std::wstring& original, const std::string& settings) {
  const std::string component = name_of(original);
  const Crashes crashes = crashes_of(component);
  if (crashes.count < kCrashesToHold || crashes.stamp != stamp_of(original) ||
      crashes.version != FOC_VERSION_STRING || crashes.settings != settings ||
      crashes.turns != switch_turns() || seconds_now() - crashes.held_at >= kHoldSeconds) {
    return std::nullopt;  // never twice here, since updated, the switch turned, or a day on: another try
  }
  return std::format(
      "{} crashed foobar2000 twice cast at {} ({}): paused at that size for a day, or until the "
      "picture is turned off and on. Any other size is tried.",
      component, settings, crashes.report);
}

Marks marks_of(const std::string& component) {
  const Crashes crashes = crashes_of(component);
  if (crashes.count == 0) {
    return {};
  }
  // (Held as blocked() would hold it - but for the DLL's own stamp, which only its file has:
  // an updated visualizer shows held here until its next try.)
  const bool held = crashes.count >= kCrashesToHold && crashes.version == FOC_VERSION_STRING &&
                    crashes.turns == switch_turns() && seconds_now() - crashes.held_at < kHoldSeconds;
  return Marks{.count = crashes.count,
               .settings = crashes.settings,
               .report = crashes.report,
               .held = held,
               .held_until = held ? crashes.held_at + kHoldSeconds : 0};
}

void forget_marks(const std::string& component) {
  fb2k::configStore::get()->setConfigString((std::string(kBlockedPrefix) + component).c_str(), "");
}

std::vector<PastCrash> past_crashes(std::size_t most) {
  // Kept as "<component>-<report>.txt" (keep()).
  std::vector<PastCrash> found;
  const fs::path folder = our_folder() / L"crashes";
  WIN32_FIND_DATAW entry{};
  HANDLE search = FindFirstFileW((folder / L"*.txt").c_str(), &entry);
  for (bool more = search != INVALID_HANDLE_VALUE; more; more = FindNextFileW(search, &entry) != 0) {
    const std::string name = utf8(fs::path(static_cast<const wchar_t*>(entry.cFileName)).stem().wstring());
    const std::size_t dash = name.rfind("-failure_");
    found.push_back(PastCrash{.written = ticks(entry.ftLastWriteTime),
                              .component = dash == std::string::npos ? std::string() : name.substr(0, dash),
                              .report = dash == std::string::npos ? name : name.substr(dash + 1)});
  }
  if (search != INVALID_HANDLE_VALUE) {
    FindClose(search);
  }
  std::ranges::sort(found,
                    [](const PastCrash& one, const PastCrash& other) { return one.written > other.written; });
  if (found.size() > most) {
    found.resize(most);
  }
  return found;
}

std::wstring crashes_folder() {
  return (our_folder() / L"crashes").wstring();
}

}  // namespace foc::visualizer_guard
