// A small log of a cast's streams, for reading real listening afterwards (the user,
// 2026-12-03: "Yes lets measure, and reduce wasted work"): a line at each drop - what
// was thrown away (waste.h) - and one for each minute played: the lead, the two buffers,
// and the worst delivery delay of each of its seconds (what lead the network needs).
// CSV, appended; at most `most_bytes`, then the file starts again and the one before is
// kept beside it as .old. About 18 KB an hour of playing.
//
// Each line is written as it comes (a few a minute): opened, appended, closed - nothing
// held open, nothing lost if foobar2000 ends. Any thread; never throws.
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>

#include "core/sync.h"

namespace foc {

class StreamLog {
 public:
  StreamLog(std::filesystem::path file, std::uintmax_t most_bytes);

  // A drop: the sound and picture made and not played, and the lead and the device's
  // buffer as it happened.
  void drop(double sound_seconds, double picture_seconds, std::uint32_t lead_ms,
            std::uint32_t device_ms) noexcept FOC_EXCLUDES(mutex_);
  // A minute played: the lead, the device's buffer and ours at its end, and the worst
  // delivery delay of each second (-1: nothing measured that second).
  void minute(std::uint32_t lead_ms, std::uint32_t device_ms, std::uint32_t queued_ms,
              std::span<const std::int32_t> delays_ms) noexcept FOC_EXCLUDES(mutex_);

 private:
  void write() noexcept FOC_REQUIRES(mutex_);

  Mutex mutex_;
  const std::filesystem::path file_;
  const std::uintmax_t most_bytes_;
  std::string line_ FOC_GUARDED_BY(mutex_);  // (kept: its room is the next line's)
};

}  // namespace foc
