// Where in its track the last seek went, for the cast picture's elapsed time: a stream
// that starts after a seek starts there, not at the track's beginning.
#pragma once

#include <SDK/foobar2000.h>

#include <chrono>
#include <optional>

namespace foc {

// The position the last seek went to, if it went there within `within` and in `track`.
[[nodiscard]] std::optional<double> recent_seek(const metadb_handle_ptr& track,
                                                std::chrono::milliseconds within);

}  // namespace foc
