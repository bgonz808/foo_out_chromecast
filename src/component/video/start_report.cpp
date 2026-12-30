// How long the last cast took to start, told where it can be seen: as an event on the
// Video page, and - for tests, with the unlisted setting below - appended to a file in
// the temporary folder.
#include <SDK/foobar2000.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>

#include "../restart/restart_report.h"
#include "core/stream_server.h"
#include "core/timing/start_timeline.h"
#include "video_board.h"

namespace foc {
namespace {

constexpr const char* kStartFileKey = "foo_out_chromecast.video.start_file";
constexpr const char* kCopySentKey = "foo_out_chromecast.video.copy_sent";

std::atomic<bool> g_to_file{false};

std::filesystem::path start_file() {
  std::wstring folder(MAX_PATH + 1, L'\0');
  folder.resize(GetTempPathW(static_cast<DWORD>(folder.size()), folder.data()));
  return std::filesystem::path(folder) / L"foo_out_chromecast-start.txt";
}

std::string text_of(std::int32_t ms) {
  return ms < 0 ? std::string("-") : std::to_string(ms);
}

void report(const start_timeline::Snapshot& start) {
  restart_report::cast_playing(start);
  if (start.resumed >= 0) {
    VideoBoard::instance().add_event(
        std::format("Device played again {} ms after the start (stalled for {} ms)", start.resumed,
                    start.resumed - start.last_stall));
    return;
  }
  if (start.stalls != 0) {
    const std::string stall =
        std::format("Device stalled {} ms after the start ({} so far)", start.last_stall, start.stalls);
    VideoBoard::instance().add_event(stall);
    // A stall right after a start: what was sent and what the device said until then.
    for (const start_timeline::Note& note : start_timeline::notes()) {
      VideoBoard::instance().add_event(std::format("  start +{} ms: {}", note.ms, note.text));
    }
    if (g_to_file.load()) {
      std::ofstream file(start_file(), std::ios::app);
      file << stall << '\n';
    }
    return;
  }
  const std::string line =
      std::format("Start: request {}, header {}, sound {}, picture {}, drawn {}, playing {} ms",
                  text_of(start.ms.at(0)), text_of(start.ms.at(1)), text_of(start.ms.at(2)),
                  text_of(start.ms.at(3)), text_of(start.ms.at(4)), text_of(start.ms.at(5)));
  VideoBoard::instance().add_event(line);
  if (g_to_file.load()) {
    std::ofstream file(start_file(), std::ios::app);
    file << line << '\n';
    // (For tests: what was sent and what the device said until it played.)
    for (const start_timeline::Note& note : start_timeline::notes()) {
      VideoBoard::instance().add_event(std::format("  start +{} ms: {}", note.ms, note.text));
    }
  }
}

// The SDK's service classes and registration macros expand to code this project's
// lint rules would reject.
// NOLINTBEGIN
class StartReport : public initquit {
 public:
  void on_init() override {
    g_to_file.store(fb2k::configStore::get()->getConfigInt(kStartFileKey, 0) != 0);
    if (g_to_file.load()) {
      std::wstring folder(MAX_PATH + 1, L'\0');
      folder.resize(GetTempPathW(static_cast<DWORD>(folder.size()), folder.data()));
      VideoBoard::instance().set_event_file(folder + L"foo_out_chromecast-events.txt");
    }
    start_timeline::set_listener(&report);
    StreamServer::copy_sent_streams(fb2k::configStore::get()->getConfigInt(kCopySentKey, 0) != 0);
  }
  void on_quit() override { start_timeline::set_listener(nullptr); }
};

initquit_factory_t<StartReport> g_start_report;
// NOLINTEND

}  // namespace
}  // namespace foc
