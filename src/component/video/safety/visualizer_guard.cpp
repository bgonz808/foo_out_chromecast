#include "visualizer_guard.h"

#include <SDK/foobar2000.h>

#include <SDK/configStore.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "component/video/video_board.h"
#include "core/log.h"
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
  std::ranges::transform(name, name.begin(), [](char letter) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
  });
  return name;
}

struct Record {
  std::string component;  // its DLL's name, lower case, without ".dll"
  std::string stamp;
  std::string version;  // of this component, when the copy was made
};

std::vector<std::string> fields_of(const std::string& line) {
  std::vector<std::string> fields;
  std::istringstream stream(line);
  for (std::string field; std::getline(stream, field, '\t');) {
    fields.push_back(field);
  }
  return fields;
}

std::map<std::string, Record> read_records() {
  constexpr std::size_t kFields = 4;
  std::map<std::string, Record> records;
  std::ifstream file(records_file());
  for (std::string line; std::getline(file, line);) {
    const std::vector<std::string> fields = fields_of(line);
    if (fields.size() >= kFields) {
      records[fields[0]] = Record{.component = fields[1], .stamp = fields[2], .version = fields[3]};
    }
  }
  return records;
}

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
  static const std::regex copy_pattern("foc-vis-copy-[0-9]+-[0-9]+");
  const std::string tail = report.substr(stack);
  for (auto match = std::sregex_iterator(tail.begin(), tail.end(), copy_pattern);
       match != std::sregex_iterator(); ++match) {
    found.insert(match->str());
  }
  return found;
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
    const std::map<std::string, Record> records = read_records();
    for (const fs::path& report : fresh) {
      for (const std::string& copy : copies_in(read_text(report))) {
        const auto record_of = records.find(copy);
        if (record_of == records.end()) {
          continue;
        }
        const Record& record = record_of->second;
        fb2k::configStore::get()->setConfigString(
            (std::string(kBlockedPrefix) + record.component).c_str(),
            (record.stamp + "\t" + record.version + "\t" + utf8(report.stem().wstring())).c_str());
        keep(report, record.component);
        const std::string told = record.component + " crashed foobar2000 while hosted for the cast (" +
                                 utf8(report.stem().wstring()) + "); it is not hosted again until it or " +
                                 "this component is updated. Report kept in " +
                                 utf8((our_folder() / L"crashes").wstring());
        log(LogLevel::Error, "{}", told);
        VideoBoard::instance().add_event("Visualizer blocked: " + told);
      }
    }
  }
  prune_records();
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
  const std::string line = utf8(fs::path(copy_file).stem().wstring()) + "\t" + name_of(original) + "\t" +
                           stamp_of(original) + "\t" + FOC_VERSION_STRING + "\n";
  // Written through to the disk: the copy may take foobar2000 down the next moment.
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

std::optional<std::string> blocked(const std::wstring& original) {
  constexpr std::size_t kFields = 3;
  const std::string component = name_of(original);
  const fb2k::stringRef stored =
      fb2k::configStore::get()->getConfigString((std::string(kBlockedPrefix) + component).c_str(), "");
  const std::vector<std::string> fields = fields_of(stored->c_str());
  if (fields.size() < kFields || fields[0] != stamp_of(original) || fields[1] != FOC_VERSION_STRING) {
    return std::nullopt;  // never blocked, or since updated: another try
  }
  return component + " crashed foobar2000 while hosted for the cast (" + fields[2] +
         "); it is not hosted again until it or this component is updated.";
}

}  // namespace foc::visualizer_guard
