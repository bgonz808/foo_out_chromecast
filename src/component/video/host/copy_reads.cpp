#include "copy_reads.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <format>
#include <span>
#include <string_view>

#include "../video_board.h"
#include "core/video/host/import_redirect.h"
#include "core/video/host/zip_names.h"

namespace foc {

namespace {

std::atomic<bool> g_note_reads{false};  // (set_note_reads)

// Each reading thread's own: a header read alone has its name in that thread's next read.
thread_local video::ZipNames t_names;

[[nodiscard]] bool is_preset(std::string_view name) noexcept {
  constexpr std::array<std::string_view, 2> kEndings{".milk", ".prjm"};
  return std::ranges::any_of(kEndings, [name](std::string_view ending) {
    return name.size() >= ending.size() &&
           std::ranges::equal(name.substr(name.size() - ending.size()), ending, [](char one, char other) {
             return std::tolower(static_cast<unsigned char>(one)) ==
                    std::tolower(static_cast<unsigned char>(other));
           });
  });
}

BOOL WINAPI read_file(HANDLE file, LPVOID buffer, DWORD wanted, LPDWORD read, LPOVERLAPPED overlapped) {
  const BOOL result = ReadFile(file, buffer, wanted, read, overlapped);
  if (result == FALSE || overlapped != nullptr || read == nullptr || buffer == nullptr ||
      !g_note_reads.load(std::memory_order_relaxed)) {
    return result;
  }
  t_names.read(std::span<const std::byte>(static_cast<const std::byte*>(buffer), *read),
               [](std::string_view name) {
                 if (is_preset(name)) {
                   VideoBoard::instance().add_event(std::format("Visualizer read: {}", name));
                 }
               });
  return result;
}

}  // namespace

void watch_copy_reads(HMODULE copy) {
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): functions as untyped addresses
  const std::array<video::ImportRedirect, 1> redirects{video::ImportRedirect{
      .library = "KERNEL32.dll", .function = "ReadFile", .replacement = reinterpret_cast<void*>(&read_file)}};
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  (void)video::redirect_imports(copy, redirects);
}

void set_note_reads(bool on) noexcept {
  g_note_reads.store(on, std::memory_order_relaxed);
}

}  // namespace foc
