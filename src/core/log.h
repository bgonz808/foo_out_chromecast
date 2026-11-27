// Logging facade. The core library knows nothing about foobar2000; the host installs
// a sink (the fb2k console, stderr in tools/tests) and the core formats into it.
#pragma once

#include <cstdint>
#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace foc {

enum class LogLevel : std::uint8_t { Debug, Info, Warning, Error };

using LogSink = std::function<void(LogLevel, std::string_view)>;

// Installs the process-wide sink; an empty function disables logging.
// The sink may be invoked concurrently from any thread.
void set_log_sink(LogSink sink);

// Messages below this level are dropped before formatting. Default: Info.
void set_log_level(LogLevel minimum);
[[nodiscard]] bool log_enabled(LogLevel level) noexcept;

void log_message(LogLevel level, std::string_view message);

template <typename... Args>
void log(LogLevel level, std::format_string<Args...> format, Args&&... args) {
  if (log_enabled(level)) {
    log_message(level, std::format(format, std::forward<Args>(args)...));
  }
}

}  // namespace foc
